/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Runs in dji_glasses. Follow the IdleManager convention used by the
 * TinkerGlass Analog mod (stock_ui.c). Only core.display's UI callback
 * touches Embedded Wizard objects. No OTG writes or simulated button events. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/eventfd.h>

#include "tg.h"
#include "tg_sym.h"
#include "../shared/usb_awake.h"

TG_MOD("rc_bridge");

static const tg_host *host;
static const tg_display_api *display;
static int listener, done;
static atomic_bool wanted;

static struct {
    void *object, *klass;
    void *(*get)(void *, void *);
    int (*state)(void *), (*reasons)(void *);
    void (*enter)(void *, void *), (*leave)(void *, void *);
} idle;

/* Resolve lazily. On N3 the UI library loads after tg_mod_init. */
static bool resolve_idle(void) {
    idle.object = tg_sym("DuPowerManagementgIdleManager");
    idle.klass = tg_sym("__vmt_DuPowerManagementIdleManager");
    *(void **)&idle.get = tg_sym("EwGetAutoObject");
    *(void **)&idle.state = tg_sym("MxPowerManagementIdleManager_OnGetState");
    *(void **)&idle.reasons = tg_sym("MxPowerManagementIdleManager_Busy");
    *(void **)&idle.enter = tg_sym("MxPowerManagementIdleManager_onBecomeBusy");
    *(void **)&idle.leave = tg_sym("MxPowerManagementIdleManager_onLeaveBusy");
    return idle.object && idle.klass && idle.get && idle.state && idle.reasons && idle.enter && idle.leave;
}

enum { ACTIVE = 0, SCREENSAVER = 1, BUSY = 3, AWAY = 4 };
enum { RELEASED = 1, PROTECTED, RETRY };

static int update_idle(bool on) {
    static bool owned;   /* UI thread only. Never undo someone else's BUSY. */
    if (!on && !owned) return RELEASED;
    void *obj = idle.get(idle.object, idle.klass);
    if (!obj) return RETRY;
    int state = idle.state(obj);
    if (state != BUSY || (idle.reasons(obj) & 0xff)) owned = false;
    if (!on) {
        if (owned) idle.leave(obj, NULL);
        owned = false;
        return RELEASED;
    }
    if (state == ACTIVE || state == SCREENSAVER || state == AWAY) {
        /* Registering a new DJI busy reason can start live view. Request the
         * state alone, and check it again after any DJI state transition. */
        idle.enter(obj, NULL);
        state = idle.state(obj);
        owned = state == BUSY;
    }
    return state == BUSY ? PROTECTED : RETRY;
}

static void apply(void *arg) {
    (void)arg;
    uint64_t result = update_idle(atomic_load(&wanted));
    /* One callback outstanding, so the nonblocking eventfd cannot fill. */
    while (write(done, &result, sizeof result) < 0 && errno == EINTR) {}
}

static int accept_client(void) {
    int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (fd < 0) return -1;
    struct ucred peer;
    socklen_t len = sizeof peer;
    if (!getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) && peer.uid == geteuid())
        return fd;
    close(fd);
    return -1;
}

/* Wait indefinitely when unused. While USB is in use, recheck four times a
 * second, including when a DJI busy reason (e.g. aircraft link) disappears. */
static void *watch(void *arg) {
    (void)arg;
    enum { FIRST = 2, N = FIRST + 4, CHECK_MS = 250 };
    struct pollfd p[N] = {{.fd = listener, .events = POLLIN}, {.fd = done, .events = POLLIN}};
    bool ack[N] = {0}, queued = false, resolved = false, active = false;
    for (int i = FIRST; i < N; i++) p[i].fd = -1;
    int timeout = -1;
    for (;;) {
        if (poll(p, N, timeout) < 0) {
            if (errno == EINTR) continue;
            /* Keep the worker alive so the last client can still release. */
            TG_LOG(host, TG_ERROR, "USB idle monitor poll failed (%d), retrying", errno);
            usleep(CHECK_MS * 1000);
            continue;
        }
        bool any = false;
        for (int i = FIRST; i < N; i++) {
            if (p[i].revents) {
                close(p[i].fd);
                p[i].fd = -1;
            }
            if (p[i].fd >= 0) any = true;
        }
        if (p[0].revents & POLLIN) {
            int fd = accept_client();
            for (int i = FIRST; fd >= 0 && i < N; i++) if (p[i].fd < 0) {
                p[i] = (struct pollfd){.fd = fd, .events = POLLIN};
                ack[i] = false;
                any = true;
                fd = -1;
            }
            if (fd >= 0) close(fd);
        }
        atomic_store(&wanted, any);
        if (p[1].revents & POLLIN) {
            uint64_t result;
            if (read(done, &result, sizeof result) != sizeof result) continue;
            queued = false;
            if (result == PROTECTED && any) {
                if (!active) TG_LOG(host, TG_INFO, "USB idle prevention active");
                active = true;
                for (int i = FIRST; i < N; i++) if (p[i].fd >= 0 && !ack[i])
                    ack[i] = send(p[i].fd, "1", 1, MSG_NOSIGNAL) == 1;
                timeout = CHECK_MS;
                continue;
            }
            if (result == RELEASED && !any) {
                if (active) TG_LOG(host, TG_INFO, "USB idle prevention released");
                active = false;
                timeout = -1;
                continue;
            }
            if (result == RETRY) {
                if (active) TG_LOG(host, TG_WARN, "USB idle state unavailable, retrying");
                active = false;
                timeout = CHECK_MS;
                continue;
            }
        }
        if (queued) continue;
        if (!resolved && any) {
            resolved = resolve_idle();
            if (!resolved) {
                TG_LOG(host, TG_ERROR, "USB idle prevention unavailable: missing DJI idle manager");
                for (int i = FIRST; i < N; i++) if (p[i].fd >= 0) {
                    close(p[i].fd);
                    p[i].fd = -1;
                }
                timeout = -1;
                continue;
            }
        }
        if (!resolved) continue;
        queued = display->ui_post(apply, NULL) == 0;
        timeout = queued ? -1 : CHECK_MS;
    }
    return NULL;
}

__attribute__((visibility("default")))
int tg_mod_init(const tg_host *h) {
    host = h;
    display = h->service_get(TG_SERVICE_DISPLAY, 2);
    if (!display || !display->ui_post) goto unavailable;
    struct sockaddr_un addr;
    socklen_t len = rc_awake_addr(&addr);
    listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listener < 0) goto unavailable;
    if (bind(listener, (struct sockaddr *)&addr, len) || listen(listener, 4)) goto close_listener;
    done = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (done < 0) goto close_listener;
    pthread_t thread;
    if (!pthread_create(&thread, NULL, watch, NULL)) {
        pthread_detach(thread);
        return 0;
    }
    close(done);
close_listener:
    close(listener);
unavailable:
    TG_LOG(h, TG_ERROR, "USB idle prevention unavailable. USB takeover disabled.");
    return 0;   /* Keep the menu, stock recovery and Bluetooth usable. */
}
