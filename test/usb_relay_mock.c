/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Use a socket pair instead of evdev, and never open DUSS or any hardware. */
#ifndef TG_HOST
#error Host tests only
#endif
#include "input.h"
#include "nrf_link.h"
#include "../firmware/rc_commands.h"
#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

bool __wrap_rc_adopt_usb(rc_input *in, int fd, const char *name, const char *path) {
    *in = (rc_input){.transport = RC_TRANSPORT_USB, .fd = fd, .hci_fd = -1,
                     .status = RC_CONNECTED, .count = 13, .reported = true};
    snprintf(in->name, sizeof in->name, "%s", name);
    snprintf(in->usb_path, sizeof in->usb_path, "%s", path);
    snprintf(in->mac, sizeof in->mac, "USB");
    for (unsigned i = 0; i < in->count; i++) in->channels[i].max = 2047;
    return true;
}

bool __wrap_rc_usb_connect(rc_input *in, const char *path) {
    (void)path;
    /* Remain disconnected through one retry. */
    static int attempts;
    if (!attempts++) return false;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair)) return false;
    return __wrap_rc_adopt_usb(in, pair[0], "Test", "reconnected");
}

bool __wrap_rc_nrf_link_open(rc_nrf_link *link) { return link->ready = true; }
bool __wrap_rc_nrf_link_probe(rc_nrf_link *link) {
    snprintf(link->version, sizeof link->version, "%s", RC_PROBE_REPLY);
    return true;
}
bool __wrap_rc_nrf_link_signal(rc_nrf_link *link, uint8_t rssi, uint8_t quality) {
    (void)rssi; (void)quality;
    return link->ready;
}
bool __wrap_rc_nrf_link_send(rc_nrf_link *link, const uint8_t frame[13]) {
    return frame && link->ready;
}
bool __wrap_rc_nrf_link_keepalive(rc_nrf_link *link) { return link->ready; }
