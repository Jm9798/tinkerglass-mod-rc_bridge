/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * rc_relay: the background program. Not in the menu, never started at boot. The UI starts
 * it in one of two modes (see relay_proto.h):
 *   - send (RC_MODE_SEND): RC takeover is ON; encode CH1-13 and feed the 100 Hz sender;
 *   - hold (RC_MODE_HOLD): the UI closed with takeover OFF; only keep the controller connected,
 *     never touching the air unit, so the next UI gets the link back without reconnecting.
 *
 *   rc_relay ATT_FD HCI_FD CONN_HANDLE REPORT_HANDLE MODE NAME MAC
 *
 * It reads the BLE controller on the inherited sockets. A lost link stops sending at once
 * and is reconnected in the background (the adapter restarted if it went away); sending
 * resumes with fresh reports. It exits only when the UI asks (handing the connection back),
 * when the TinkerGlass session ends, or on SIGTERM; then, if no UI is open, it disconnects
 * the controller and turns Bluetooth off.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   /* accept4, MSG_CMSG_CLOEXEC */
#endif
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "ble_radio.h"
#include "channels.h"
#include "config.h"
#include "input.h"
#include "relay_proto.h"
#include "s2_codec.h"
#include "sender.h"
#include "usb_awake.h"
#include "tgc.h"

static const char APP[] = "rc_bridge";
enum { MAX_CLIENTS = 4, POLL_MS = 100, SESSION_CHECK_MS = 500, RETRY_MS = 1000 };

static volatile sig_atomic_t g_stop;
static void on_stop(int sig) { (void)sig; g_stop = 1; }

typedef struct {
    int tgd_pid;
    int ui_pid;
} session_id;

static session_id read_session(void) {
    char line[512], path[TGC_PATH_MAX];
    session_id s = {0};
    tgc_join(path, sizeof path, TG_PATH_RUN, TG_FILE_SESSION);
    if (tgc_read(path, line, sizeof line) > 0 &&
        sscanf(line, "mode=%*s tgd=%d ui=%d", &s.tgd_pid, &s.ui_pid) == 2) return s;
    return (session_id){0};
}

static bool same_session(session_id expected) {
    session_id now = read_session();
    return expected.tgd_pid > 1 && expected.ui_pid > 1 &&
           now.tgd_pid == expected.tgd_pid && now.ui_pid == expected.ui_pid &&
           tgc_session_running();
}

static int listen_socket(void) {
    static const char name[] = RC_RELAY_SOCKET;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    memcpy(addr.sun_path + 1, name, sizeof name - 1);
    socklen_t size = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + sizeof name);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (bind(fd, (const struct sockaddr *)&addr, size) < 0 || listen(fd, MAX_CLIENTS) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void feed(rc_sender *sender, const rc_input *input, const rc_config *cfg, uint8_t stick_mode) {
    rc_plan plan;
    uint8_t frame[13];
    rc_plan_build(&plan, input, cfg);
    if (rc_s2_encode_mode(input, &plan, stick_mode, frame)) rc_sender_publish(sender, frame, tgc_mono_ms());
    else rc_sender_clear(sender);
}

/* Reconnecting blocks for seconds (LE connection, pairing, GATT), so it runs off the loop
 * that answers the UI. */
typedef struct {
    pthread_t thread;
    bool running;
    _Atomic bool done;
    bool ok;
    bool is_usb;
    bool adapter_down;             /* the last attempt found hci0 down */
    unsigned attempts;
    uint8_t addr[6], type;
    char name[64];
    rc_input link;
} reconnect_job;

static void *reconnect_run(void *arg) {
    reconnect_job *job = arg;
    job->ok = false;
    if (job->is_usb) {
        job->adapter_down = false;
        job->ok = rc_usb_connect(&job->link, NULL);
        goto out;
    }
    job->adapter_down = rc_ble_radio_state() != 2;
    if (job->adapter_down && !rc_ble_radio_prepare()) goto out;
    job->ok = rc_connect_device(&job->link, job->addr, job->type, job->name);
out:
    atomic_store(&job->done, true);
    return NULL;
}

static bool parse_mac(const char *s, uint8_t addr[6]) {
    unsigned v[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &v[5], &v[4], &v[3], &v[2], &v[1], &v[0]) != 6) return false;
    for (int i = 0; i < 6; ++i) addr[i] = (uint8_t)v[i];
    return true;
}

static void send_status(int fd, rc_sender *sender, const rc_input *input, int sending,
                        uint8_t stick_mode, bool linked, int64_t lost_ms) {
    rc_relay_status st = {.magic = RC_RELAY_MAGIC, .sending = sending,
                          .transport = (int32_t)input->transport,
                          .stick_mode = (int32_t)stick_mode,
                          .linked = linked, .lost_s = linked ? 0 : (uint32_t)(lost_ms / 1000),
                          .count = input->count < RC_RELAY_SHOWN ? input->count : RC_RELAY_SHOWN};
    rc_tx_state state;
    rc_sender_stats(sender, &state, &st.sent, &st.failed);
    rc_sender_version(sender, st.fw_version, sizeof st.fw_version);
    st.tx_state = state;
    snprintf(st.name, sizeof st.name, "%s", input->name);
    snprintf(st.mac, sizeof st.mac, "%s", input->mac);
    memcpy(st.channels, input->channels, st.count * sizeof st.channels[0]);
    (void)send(fd, &st, sizeof st, MSG_NOSIGNAL);
}

static bool hand_back(int fd, const rc_input *input) {
    rc_relay_handback back = {.magic = RC_RELAY_MAGIC, .transport = (int32_t)input->transport,
                              .conn_handle = input->ble_conn_handle,
                              .report_handle = input->ble_report_handle};
    snprintf(back.name, sizeof back.name, "%s", input->name);
    snprintf(back.mac, sizeof back.mac, "%s", input->mac);
    snprintf(back.usb_path, sizeof back.usb_path, "%s", input->usb_path);
    int fds[2] = {input->fd, input->hci_fd};
    size_t fd_bytes = input->transport == RC_TRANSPORT_USB ? sizeof(int) : sizeof fds;
    char control[CMSG_SPACE(sizeof fds)];
    memset(control, 0, sizeof control);
    struct iovec iov = {.iov_base = &back, .iov_len = sizeof back};
    struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = control, .msg_controllen = (socklen_t)CMSG_SPACE(fd_bytes)};
    if (input->fd < 0) {                   /* lost: say so, hand back nothing */
        msg.msg_control = NULL;
        msg.msg_controllen = 0;
        (void)sendmsg(fd, &msg, MSG_NOSIGNAL);
        return false;
    }
    struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(fd_bytes);
    memcpy(CMSG_DATA(c), fds, fd_bytes);
    return sendmsg(fd, &msg, MSG_NOSIGNAL) == (ssize_t)sizeof back;
}

int main(int argc, char **argv) {
    if (argc != 8) {
        fprintf(stderr, "Usage: %s ATT_FD HCI_FD CONN_HANDLE REPORT_HANDLE MODE NAME MAC\n", argv[0]);
        return 2;
    }
    signal(SIGTERM, on_stop);
    signal(SIGINT, on_stop);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    bool is_usb = strcmp(argv[5], RC_MODE_USB_SEND) == 0 || strcmp(argv[5], RC_MODE_USB_HOLD) == 0;
    bool sending = strcmp(argv[5], RC_MODE_SEND) == 0 || strcmp(argv[5], RC_MODE_USB_SEND) == 0;
    if (!sending && strcmp(argv[5], RC_MODE_HOLD) != 0 && strcmp(argv[5], RC_MODE_USB_HOLD) != 0) return 2;
    rc_config cfg;
    if (!rc_config_load(&cfg) && sending) return 1;
    /* Acquire an independent hold before advertising a running relay. It
     * stays open through USB reconnects and ends with this process. */
    int awake_fd = -1;
    if (is_usb && sending) {
        awake_fd = rc_awake_open();
        if (!rc_awake_ready(awake_fd, 1000)) {
            tgc_log('E', APP, "Relay cannot confirm USB idle prevention");
            if (awake_fd >= 0) close(awake_fd);
            return 1;
        }
    }
    int listener = listen_socket();
    static rc_input input = {.fd = -1, .hci_fd = -1};
    if (is_usb) {
        if (!rc_adopt_usb(&input, atoi(argv[1]), argv[6], argv[7])) {
            tgc_log('E', APP, "Relay cannot adopt USB fd");
            if (listener >= 0) close(listener);
            return 1;
        }
    } else {
        rc_adopt(&input, atoi(argv[1]), atoi(argv[2]), (uint16_t)atoi(argv[3]), (uint16_t)atoi(argv[4]),
                 argv[6], argv[7]);
    }
    (void)rc_config_select_profile(&cfg, input.transport, input.mac, input.name);
    if (listener < 0) {
        /* Another relay already runs: leave the link to the UI. */
        tgc_log('E', APP, "Relay cannot start (already running)");
        rc_detach(&input);
        return 1;
    }

    static rc_sender sender;           /* zeroed: not running in hold mode */
    if (sending && !rc_sender_start(&sender)) {
        tgc_log('E', APP, "Relay cannot start its sender");
        rc_detach(&input);
        return 1;
    }
    session_id session = read_session();
    /* The control loop (reads the controller, hands frames on, only blocks in poll) runs
     * real-time; reconnect and the tools it starts stay at normal priority (set below). */
    if (rc_set_realtime("relay")) tgc_log('I', APP, "Relay at real-time priority %d", RC_RT_PRIORITY);
    char aircraft[32] = "";
    uint8_t stick_mode = RC_STICK_MODE_RC3;
    (void)rc_s2_detect_mode(&stick_mode, aircraft, sizeof aircraft);
    if (sending) tgc_log('I', APP, "Relay ON (%s, %s -> 0x%02x %s): %s [%s] -> nRF firmware",
                         is_usb ? "USB" : "BLE",
                         aircraft[0] ? aircraft : "default", stick_mode,
                         stick_mode == RC_STICK_MODE_O4 ? "O4/O3 SBUS" : "Avata/RC3",
                         input.name, is_usb ? input.usb_path : input.mac);
    else tgc_log('I', APP, "Holding %s [%s] while the UI is closed (not sending)",
                 input.name, is_usb ? input.usb_path : input.mac);

    if (is_usb && sending) {
        rc_sender_set_signal(&sender, -40); /* Wired USB link: constant full signal bars. */
        feed(&sender, &input, &cfg, stick_mode); /* Publish initial evdev axis/button state immediately. */
    }

    /* Reconnect target: USB scans /dev/input/event*; BLE uses saved or current MAC. */
    static reconnect_job job;
    job.is_usb = is_usb;
    snprintf(job.name, sizeof job.name, "%s", input.name);
    job.type = 1;
    if (!is_usb) {
        if (cfg.has_saved && strcmp(cfg.saved_mac, input.mac) == 0) {
            memcpy(job.addr, cfg.saved_addr, 6);
            job.type = cfg.saved_type;
        } else if (!parse_mac(input.mac, job.addr)) {
            tgc_log('W', APP, "No controller address to reconnect to");
        }
    }

    int clients[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; ++i) clients[i] = -1;
    int64_t next_check = 0, next_rssi = 0, next_usb_keep = 0, lost_at = 0, next_attempt = 0, next_summary = 0;
    int session_miss = 0;
    rc_input_quiet(true);       /* one summary a minute instead of a warning per attempt */
    bool handed_back = false, switched_off = false;
    const char *why = "stop signal";

    while (!g_stop) {
        int64_t now = tgc_mono_ms();
        if (now >= next_check) {
            if (same_session(session)) session_miss = 0;
            else if (++session_miss >= 3) { why = "session ended"; break; }
            next_check = now + SESSION_CHECK_MS;
        }
        if (sending && input.fd >= 0 && now >= next_rssi) {
            char cur_aircraft[32] = "";
            uint8_t next_mode = stick_mode;
            if (rc_s2_detect_mode(&next_mode, cur_aircraft, sizeof cur_aircraft) && next_mode != stick_mode) {
                stick_mode = next_mode;
                tgc_log('I', APP, "Aircraft changed to '%s' -> stick mode 0x%02x (%s)",
                        cur_aircraft, stick_mode,
                        stick_mode == RC_STICK_MODE_O4 ? "O4/O3 SBUS" : "Avata/RC3");
                /* Refresh immediately for USB (evdev is quiet when sticks stay still);
                 * for BLE, wait for the next fresh report so a stalled link stays failsafe. */
                if (is_usb) {
                    feed(&sender, &input, &cfg, stick_mode);
                    next_usb_keep = now + 50;
                }
            }
            if (is_usb) {
                rc_sender_set_signal(&sender, -40);
            } else {
                int8_t rssi = 0;
                if (rc_read_ble_rssi(&input, &rssi)) rc_sender_set_signal(&sender, rssi);
            }
            next_rssi = now + 2000;
        }
        /* USB evdev only emits events on axis/button changes; keep freshness alive while plugged in. */
        if (is_usb && sending && input.fd >= 0 && now >= next_usb_keep) {
            feed(&sender, &input, &cfg, stick_mode);
            next_usb_keep = now + 50;
        }

        /* Lost controller: reconnect in the background until it is back. */
        if (input.fd < 0) {
            if (job.running && atomic_load(&job.done)) {
                pthread_join(job.thread, NULL);
                job.running = false;
                if (job.ok) {
                    input = job.link;              /* takes over the sockets */
                    (void)rc_config_select_profile(&cfg, input.transport, input.mac, input.name);
                    (void)rc_s2_detect_mode(&stick_mode, NULL, 0);
                    if (is_usb && sending) {
                        rc_sender_set_signal(&sender, -40);
                        feed(&sender, &input, &cfg, stick_mode);
                        next_usb_keep = now + 50;
                    }
                    tgc_log('I', APP, "Controller back after %lld s (%u attempts); %s",
                            (long long)((now - lost_at) / 1000), job.attempts,
                            sending ? "sending resumes with fresh reports" : "holding");
                } else {
                    next_attempt = now + RETRY_MS;
                }
            }
            if (input.fd < 0 && now >= next_summary) {
                if (next_summary)
                    tgc_log('W', APP, "Still reconnecting after %lld s (%u attempts%s); not sending",
                            (long long)((now - lost_at) / 1000), job.attempts,
                            job.adapter_down ? ", Bluetooth adapter was down" : ", controller not answering");
                next_summary = now + 60000;
            }
            if (input.fd < 0 && !job.running && now >= next_attempt) {
                ++job.attempts;
                job.link = (rc_input){.fd = -1, .hci_fd = -1};
                atomic_store(&job.done, false);
                pthread_attr_t attr;
                struct sched_param normal = {.sched_priority = 0};
                pthread_attr_init(&attr);
                pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
                pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
                pthread_attr_setschedparam(&attr, &normal);
                job.running = pthread_create(&job.thread, &attr, reconnect_run, &job) == 0;
                pthread_attr_destroy(&attr);
                if (!job.running) next_attempt = now + RETRY_MS;
            }
        }

        struct pollfd p[2 + MAX_CLIENTS] = {
            {.fd = input.fd, .events = POLLIN}, {.fd = listener, .events = POLLIN}};
        for (int i = 0; i < MAX_CLIENTS; ++i) p[2 + i] = (struct pollfd){.fd = clients[i], .events = POLLIN};
        /* In USB sending mode, wake every <= 40 ms so next_usb_keep (50 ms) never misses
         * the 120 ms sender stale timeout when the UI is closed and sticks are motionless. */
        int poll_ms = (is_usb && sending && input.fd >= 0) ? 40 : POLL_MS;
        if (poll(p, 2 + MAX_CLIENTS, poll_ms) < 0 && errno != EINTR) { why = "poll failed"; break; }

        if (input.fd >= 0 && p[0].revents && rc_update(&input, 0)) {
            if (input.fd < 0) {
                rc_sender_clear(&sender);          /* stop at once: the flight controller fails safe */
                lost_at = tgc_mono_ms();
                next_attempt = 0;
                job.attempts = 0;
                next_summary = lost_at + 60000;
                tgc_log('W', APP, "Controller lost; sending stopped, reconnecting");
            } else if (sending) {
                feed(&sender, &input, &cfg, stick_mode);
                if (is_usb) next_usb_keep = tgc_mono_ms() + 50;
            }
        }
        if (p[1].revents & POLLIN) {
            int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
            for (int i = 0; fd >= 0 && i < MAX_CLIENTS; ++i)
                if (clients[i] < 0) { clients[i] = fd; fd = -1; }
            if (fd >= 0) close(fd);
        }
        for (int i = 0; i < MAX_CLIENTS && !switched_off; ++i) {
            if (clients[i] < 0 || !p[2 + i].revents) continue;
            char cmd;
            if (recv(clients[i], &cmd, 1, 0) != 1) {
                close(clients[i]);
                clients[i] = -1;
            } else if (cmd == RC_RELAY_QUERY) {
                send_status(clients[i], &sender, &input, sending, stick_mode, input.fd >= 0,
                            tgc_mono_ms() - lost_at);
            } else if (cmd == RC_RELAY_STOP) {
                rc_sender_stop(&sender);       /* no frame after the switch went OFF */
                if (job.running) {             /* let a reconnect finish, then hand that back */
                    pthread_join(job.thread, NULL);
                    job.running = false;
                    if (job.ok && input.fd < 0) input = job.link;
                }
                handed_back = hand_back(clients[i], &input);
                why = handed_back ? "switched OFF" : "switched OFF while the controller was lost";
                switched_off = true;
            }
        }
        if (switched_off) break;
    }

    rc_sender_stop(&sender);
    if (job.running) {
        pthread_join(job.thread, NULL);
        if (job.ok && input.fd < 0) input = job.link;
        else if (job.ok) rc_close(&job.link);
    }
    bool ui_open = false;
    for (int i = 0; i < MAX_CLIENTS; ++i)
        if (clients[i] >= 0) {
            ui_open = true;
            close(clients[i]);
        }
    close(listener);
    if (awake_fd >= 0) close(awake_fd);
    if (handed_back) {
        rc_detach(&input);                 /* the UI owns the link again */
    } else {
        rc_close(&input);
        if (!ui_open && !is_usb) rc_ble_radio_stop();  /* nobody left to turn Bluetooth off */
    }
    tgc_log('I', APP, "Relay OFF: %s", why);
    return 0;
}
