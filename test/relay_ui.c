/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Linux integration test. Run with test/run.sh. */
#define main rc_ui_main
#include "../src/ui/app.c"
#undef main
#include <assert.h>
#include <fcntl.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/time.h>

int main(void) {
    assert(getenv("TG_ROOT"));
    char run[TGC_PATH_MAX], path[TGC_PATH_MAX];
    tgc_path(run, sizeof run, TG_PATH_RUN);
    assert(tgc_mkdirs(run, 0755) == 0);
    tgc_join(path, sizeof path, TG_PATH_RUN, "session.lock");
    int lock = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    assert(lock >= 0 && flock(lock, LOCK_EX) == 0);
    tgc_join(path, sizeof path, TG_PATH_RUN, TG_FILE_SESSION);
    assert(tgc_write_str(path, "mode=test tgd=2 ui=3 started=123") == 0);

    int att[2], hci[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, att) == 0);
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, hci) == 0);
    app a = {.relay.fd = -1};
    rc_adopt(&a.input, att[0], hci[0], 0, 1, "Test", "00:00:00:00:00:01");
    rc_config_defaults(&a.cfg);
    assert(rc_config_save(&a.cfg));
    assert(rc_relay_start(&a.relay, &a.input, RC_MODE_HOLD));
    uint8_t report[20] = {0x1b, 1, 0, 1};
    assert(write(att[1], report, sizeof report) == sizeof report);
    rc_relay_status status;
    for (int i = 0; i < 50; ++i) {
        assert(rc_relay_query(&a.relay, &status));
        if (status.channels[8].value == 1) break;
        usleep(10000);
    }
    assert(status.channels[8].value == 1 && !status.sending && status.sent == 0);

    /* Lose one query reply while the real relay stays alive. */
    rc_relay_release(&a.relay);
    int quiet[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, quiet) == 0);
    struct timeval timeout = {.tv_usec = 10000};
    assert(setsockopt(quiet[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0);
    a.relay.fd = quiet[0];
    assert(!relay_refresh(&a) && a.relay_unknown && a.takeover_on);
    close(quiet[1]);
    assert(relay_refresh(&a) && !a.relay_unknown && !a.takeover_on && a.input.fd >= 0);
    /* Let the holding process release its listener after the descriptor transfer. */
    rc_relay_client previous = {.fd = -1};
    for (int i = 0; i < 100 && rc_relay_attach(&previous); ++i) {
        rc_relay_release(&previous);
        usleep(10000);
    }
    assert(rc_relay_start(&a.relay, &a.input, RC_MODE_SEND));
    assert(relay_refresh(&a) && a.takeover_on && a.relay_status.sending);
    struct ucred peer;
    socklen_t peer_len = sizeof peer;
    assert(getsockopt(a.relay.fd, SOL_SOCKET, SO_PEERCRED, &peer, &peer_len) == 0);
    assert(kill(peer.pid, SIGSTOP) == 0);
    bool uncertain = !relay_refresh(&a) && a.relay_unknown && a.takeover_on;
    assert(kill(peer.pid, SIGCONT) == 0);
    assert(uncertain);
    assert(relay_refresh(&a) && !a.relay_unknown && a.takeover_on && a.relay_status.sending);
    assert(takeover_off(&a) && a.input.fd >= 0 && !a.takeover_on);

    /* Per-controller profile isolation: BLE, USB Radio A, and USB Radio B (same VID:PID). */
    rc_config pcfg;
    rc_config_defaults(&pcfg);
    pcfg.input_mode = RC_TRANSPORT_BLE;
    pcfg.has_saved = true;
    snprintf(pcfg.saved_mac, sizeof pcfg.saved_mac, "AA:BB:CC:DD:EE:01");
    snprintf(pcfg.saved_name, sizeof pcfg.saved_name, "ELRS-BLE");
    pcfg.source[4] = 9;
    pcfg.reversed[RC_THROTTLE] = true;
    assert(rc_config_save(&pcfg));
    /* Simulate legacy config load (no active_profile) -> auto-migrates to ble_aabbccddee01. */
    assert(rc_config_load(&pcfg));
    assert(strcmp(pcfg.active_profile, "ble_aabbccddee01") == 0);
    assert(pcfg.source[4] == 9 && pcfg.reversed[RC_THROTTLE]);
    /* First USB radio gets clean defaults and independent save. */
    assert(rc_config_select_profile(&pcfg, RC_TRANSPORT_USB, "USB:1209:4F54", "RadioMaster Boxer"));
    assert(strcmp(pcfg.active_profile, "usb_12094f54_radiomaster_boxer") == 0);
    assert(pcfg.source[4] == 4 && !pcfg.reversed[RC_THROTTLE]);
    pcfg.source[4] = 11;
    pcfg.reversed[RC_ROLL] = true;
    assert(rc_config_save(&pcfg));
    /* Second EdgeTX USB radio (same VID:PID, different name) gets its own distinct profile. */
    assert(rc_config_select_profile(&pcfg, RC_TRANSPORT_USB, "USB:1209:4F54", "RadioMaster Pocket"));
    assert(strcmp(pcfg.active_profile, "usb_12094f54_radiomaster_pocket") == 0);
    assert(pcfg.source[4] == 4 && !pcfg.reversed[RC_ROLL]);
    pcfg.source[4] = 12;
    assert(rc_config_save(&pcfg));
    /* Switching back restores each controller's exact mapping. */
    assert(rc_config_select_profile(&pcfg, RC_TRANSPORT_BLE, "AA:BB:CC:DD:EE:01", "ELRS-BLE"));
    assert(pcfg.source[4] == 9 && pcfg.reversed[RC_THROTTLE] && !pcfg.reversed[RC_ROLL]);
    assert(rc_config_select_profile(&pcfg, RC_TRANSPORT_USB, "USB:1209:4F54", "RadioMaster Boxer"));
    assert(pcfg.source[4] == 11 && !pcfg.reversed[RC_THROTTLE] && pcfg.reversed[RC_ROLL]);
    assert(rc_config_select_profile(&pcfg, RC_TRANSPORT_USB, "USB:1209:4F54", "RadioMaster Pocket"));
    assert(pcfg.source[4] == 12 && !pcfg.reversed[RC_ROLL]);

    assert(setenv("TG_ROOT", "/dev/null", 1) == 0);
    a.cfg.reversed[RC_THROTTLE] = true;
    assert(!takeover_on(&a) && !a.takeover_on && a.input.fd >= 0);
    assert(strcmp(a.notice_title, "Settings not saved") == 0);
    rc_detach(&a.input);
    close(att[1]);
    close(hci[1]);
    close(lock);
    puts("RC hold, status recovery, handback and failed save OK");
}
