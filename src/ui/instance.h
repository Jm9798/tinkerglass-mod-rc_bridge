/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_INSTANCE_H
#define RC_INSTANCE_H

#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* One UI at a time (abstract socket, gone with the process). */
static int instance_lock(void) {
    static const char name[] = "tinkerglass.rc_bridge";
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    memcpy(addr.sun_path + 1, name, sizeof name - 1);
    socklen_t size = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + sizeof name);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && bind(fd, (const struct sockaddr *)&addr, size) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

#endif
