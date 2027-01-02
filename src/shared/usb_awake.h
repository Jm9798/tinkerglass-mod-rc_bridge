/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_USB_AWAKE_H
#define RC_USB_AWAKE_H

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* Each connection requests a hold on DJI's idle timer. The menu and background
 * relay own independent sockets. Closing the last one (even on a crash) ends
 * the request. This is separate from the nRF and USB report keepalives. */
static inline socklen_t rc_awake_addr(struct sockaddr_un *addr) {
#ifdef TG_HOST
    static const char name[] = "tinkerglass.rc_bridge.usb_awake.test";
#else
    static const char name[] = "tinkerglass.rc_bridge.usb_awake";
#endif
    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    memcpy(addr->sun_path + 1, name, sizeof name - 1);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + sizeof name);
}

static inline int rc_awake_open(void) {
    struct sockaddr_un addr;
    socklen_t len = rc_awake_addr(&addr);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    if (connect(fd, (struct sockaddr *)&addr, len) == 0) return fd;
    close(fd);
    return -1;
}

/* Keep the one-byte acknowledgement queued for repeated checks. A dropped
 * connection invalidates it even if the byte is still in the receive buffer. */
static inline bool rc_awake_ready(int fd, int timeout_ms) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    char ack;
    return fd >= 0 && poll(&p, 1, timeout_ms) == 1 && p.revents == POLLIN &&
           recv(fd, &ack, 1, MSG_PEEK | MSG_DONTWAIT) == 1 && ack == '1';
}

#endif
