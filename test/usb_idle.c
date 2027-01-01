/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Run with the real menu, preload monitor and relay on the host. */
#ifndef TG_HOST
#error Host tests only
#endif
#include <assert.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/file.h>
#include "tg.h"
#define main app_main
#include "../src/ui/app.c"
#undef main

/* Fake the DJI symbols, including the two exported data symbols. */
enum { ACTIVE = 0, SAVER = 1, BUSY = 3, AWAY = 4 };
int DuPowerManagementgIdleManager, __vmt_DuPowerManagementIdleManager;
static atomic_int state, reasons, released, rejected;
static atomic_bool full, missing;
static _Thread_local bool in_ui;
void *EwGetAutoObject(void *object, void *klass) {
    assert(in_ui && object == &DuPowerManagementgIdleManager && klass == &__vmt_DuPowerManagementIdleManager);
    return missing ? NULL : object;
}
int MxPowerManagementIdleManager_OnGetState(void *obj) { assert(in_ui && obj); return state; }
int MxPowerManagementIdleManager_Busy(void *obj) { assert(in_ui && obj); return reasons; }
void MxPowerManagementIdleManager_onBecomeBusy(void *obj, void *sender) {
    assert(in_ui && obj && !sender);
    state = BUSY;
}
void MxPowerManagementIdleManager_onLeaveBusy(void *obj, void *sender) {
    assert(in_ui && obj && !sender && !reasons && state == BUSY);
    state = ACTIVE;
}
static int post(void (*fn)(void *), void *arg) {
    if (full) {
        rejected++;
        return -1;
    }
    in_ui = true;
    fn(arg);
    in_ui = false;
    return 0;
}
static const void *service(const char *name, int ver) {
    static const tg_display_api display = {.ui_post = post};
    return !strcmp(name, TG_SERVICE_DISPLAY) && ver == 2 ? &display : NULL;
}
static void monitor_log(char level, const char *mod, const char *message, ...) {
    (void)level; (void)mod;
    if (strstr(message, "prevention released")) released++;
}

#define WAIT_FOR(expr) do { \
    int n = 0; while (!(expr)) { assert(n++ < 250); usleep(10000); } \
} while (0)

int main(void) {
    static const tg_host h = {.mod_id = "rc_bridge", .log = monitor_log, .service_get = service};
    char path[TGC_PATH_MAX];
    assert(getenv("TG_ROOT") && getenv("TG_ROOT")[0]);
    tgc_path(path, sizeof path, TG_PATH_RUN);
    assert(tgc_mkdirs(path, 0755) == 0);
    tgc_join(path, sizeof path, TG_PATH_RUN, "session.lock");
    int lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    assert(lock >= 0 && !flock(lock, LOCK_EX));
    tgc_join(path, sizeof path, TG_PATH_RUN, TG_FILE_SESSION);
    assert(!tgc_write_str(path, "mode=test tgd=2 ui=3 started=123"));

    app a = {.relay.fd = -1, .awake_fd = -1};
    rc_config_defaults(&a.cfg);
    a.cfg.input_mode = RC_TRANSPORT_USB;
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, pair));
    assert(rc_adopt_usb(&a.input, pair[0], "Test", "original"));
    assert(!takeover_on(&a) && !strcmp(a.notice_title, "USB takeover blocked"));
    assert(!tg_mod_init(&h));
    a.demo = true;
    usb_idle_sync(&a);
    assert(a.awake_fd < 0);
    a.demo = false;
    full = true;
    usb_idle_sync(&a);
    assert(a.awake_fd >= 0 && !rc_awake_ready(a.awake_fd, 50));
    missing = true;
    full = false;
    assert(!rc_awake_ready(a.awake_fd, 350));
    missing = false;
    assert(rc_awake_ready(a.awake_fd, 1000) && state == BUSY);
    state = SAVER;
    WAIT_FOR(state == BUSY);
    assert(takeover_on(&a));
    WAIT_FOR(relay_refresh(&a) && a.relay_status.sent > 0);

    /* Menu closes. While reconnecting, only the relay holds the goggles awake. */
    rc_relay_release(&a.relay);
    close(a.awake_fd);
    a.awake_fd = -1;
    close(pair[1]);
    WAIT_FOR(relay_refresh(&a) && a.relay_lost);
    state = AWAY;
    WAIT_FOR(state == BUSY);
    WAIT_FOR(relay_refresh(&a) && !a.relay_lost);
    assert(!released);
    usb_idle_sync(&a);
    assert(rc_awake_ready(a.awake_fd, 1000));
    assert(takeover_off(&a) && !strcmp(a.input.usb_path, "reconnected"));
    rc_close(&a.input);
    assert(state == BUSY && !released);
    a.cfg.input_mode = RC_TRANSPORT_BLE;
    /* If the UI queue is full at menu exit, retry the final release. */
    int before = rejected;
    full = true;
    usb_idle_sync(&a);
    WAIT_FOR(rejected > before);
    assert(!released && state == BUSY);
    full = false;
    WAIT_FOR(released == 1);
    assert(a.awake_fd < 0 && state == ACTIVE);

    /* Do not release a pre-existing hold, or a new reason acquired by DJI. */
    state = BUSY;
    int other = rc_awake_open();
    assert(rc_awake_ready(other, 1000));
    close(other);
    WAIT_FOR(released == 2);
    assert(state == BUSY);
    state = ACTIVE;
    other = rc_awake_open();
    assert(rc_awake_ready(other, 1000));
    reasons = 1;
    close(other);
    WAIT_FOR(released == 3);
    assert(state == BUSY);
    close(lock);
    puts("USB idle prevention, relay handoff, reconnect, release and DJI ownership OK");
}
