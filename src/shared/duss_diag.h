/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_DUSS_DIAG_H
#define RC_DUSS_DIAG_H

#include <dirent.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* The test/diag host is shared with the hub's IMU helper. Check its actual
 * abstract datagram socket, independent of which mod asked for the IMU. */
#define RC_DIAG_HOST 0x1e07u
#define RC_DIAG_NAME "/duss/mb/0x1e07"
static const struct sockaddr_un rc_diag_addr = {
    .sun_family = AF_UNIX, .sun_path = "\0" RC_DIAG_NAME
};
/* Include the leading NUL only. Every byte counts in an abstract address. */
enum { RC_DIAG_LEN = offsetof(struct sockaddr_un, sun_path) + sizeof RC_DIAG_NAME };

/* The nonzero values are also reserved exit codes of rc_flash. */
typedef enum { RC_DIAG_OK = 0, RC_DIAG_BUSY = 3, RC_DIAG_ERROR = 4 } rc_diag_status;

static inline const char *rc_diag_problem(rc_diag_status status) {
    return status == RC_DIAG_BUSY ? "DUSS 0x1E07 is in use" : "Cannot verify DUSS 0x1E07";
}

/* A datagram socket already connected to a specific peer can reject connect.
 * In that case the kernel's socket list can still confirm a conflict. */
static inline rc_diag_status rc_diag_check_rejected(void) {
    FILE *sockets = fopen("/proc/net/unix", "r");
    if (!sockets) return RC_DIAG_ERROR;
    char line[256], path[109];
    unsigned type;
    rc_diag_status status = RC_DIAG_ERROR;
    while (fgets(line, sizeof line, sockets)) {
        if (sscanf(line, "%*s %*s %*s %*s %x %*s %*s %108[^\n]", &type, path) == 2 &&
            type == SOCK_DGRAM && strcmp(path, "@" RC_DIAG_NAME) == 0) {
            status = RC_DIAG_BUSY;
            break;
        }
    }
    fclose(sockets);
    return status;
}

/* A datagram connect does not bind the target or deliver a packet. Only a
 * missing peer means the address is free. Other errors must block flashing. */
static inline rc_diag_status rc_diag_check(void) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return RC_DIAG_ERROR;
    int r;
    do {
        r = connect(fd, (const struct sockaddr *)&rc_diag_addr, RC_DIAG_LEN);
    } while (r < 0 && errno == EINTR);
    int error = errno;
    close(fd);
    if (r == 0) return RC_DIAG_BUSY;
    return error == ECONNREFUSED ? RC_DIAG_OK : rc_diag_check_rejected();
}

/* The DUSS library may report success even if bind failed. Verify the client
 * actually acquired this socket before sending anything, including DFU. */
static inline rc_diag_status rc_diag_verify_owner(void) {
    DIR *fds = opendir("/proc/self/fd");
    if (!fds) return RC_DIAG_ERROR;
    struct dirent *entry;
    while ((entry = readdir(fds))) {
        if (entry->d_name[0] == '.') continue;
        int fd = atoi(entry->d_name);
        struct sockaddr_un addr;
        socklen_t len = sizeof addr;
        int type;
        socklen_t type_len = sizeof type;
        if (getsockname(fd, (struct sockaddr *)&addr, &len) == 0 &&
            len == RC_DIAG_LEN && addr.sun_family == AF_UNIX &&
            memcmp(addr.sun_path, rc_diag_addr.sun_path, sizeof RC_DIAG_NAME) == 0 &&
            getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &type_len) == 0 && type == SOCK_DGRAM) {
            closedir(fds);
            return RC_DIAG_OK;
        }
    }
    closedir(fds);
    return rc_diag_check() == RC_DIAG_BUSY ? RC_DIAG_BUSY : RC_DIAG_ERROR;
}

#endif
