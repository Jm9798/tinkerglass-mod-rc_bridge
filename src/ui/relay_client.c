/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   /* MSG_CMSG_CLOEXEC */
#endif
#include "relay_client.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tgc.h"

static const char APP[] = "rc_bridge";

static socklen_t relay_addr(struct sockaddr_un *addr) {
    static const char name[] = RC_RELAY_SOCKET;
    memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    memcpy(addr->sun_path + 1, name, sizeof name - 1);
    return (socklen_t)(offsetof(struct sockaddr_un, sun_path) + sizeof name);
}

static int connect_relay(void) {
    struct sockaddr_un addr;
    socklen_t size = relay_addr(&addr);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (const struct sockaddr *)&addr, size) == 0) {
        struct timeval tv = {.tv_sec = 1};
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        return fd;
    }
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}

bool rc_relay_attach(rc_relay_client *client) {
    client->fd = connect_relay();
    return client->fd >= 0;
}

static bool relay_path(char out[TGC_PATH_MAX]) {
    ssize_t n = readlink("/proc/self/exe", out, TGC_PATH_MAX - 1);
    if (n <= 0 || n >= TGC_PATH_MAX - 1) return false;
    out[n] = '\0';
    char *slash = strrchr(out, '/');
    if (!slash || (size_t)(slash + 1 - out) + sizeof RC_RELAY_BIN > TGC_PATH_MAX) return false;
    memcpy(slash + 1, RC_RELAY_BIN, sizeof RC_RELAY_BIN);
    return true;
}

/* The relay must not inherit the UI's display, lease or key descriptors. Runs between fork
 * and exec, so only async-signal-safe calls. */
static void close_other_fds(int keep_a, int keep_b) {
    long max = sysconf(_SC_OPEN_MAX);
    if (max < 0 || max > 4096) max = 4096;
    for (int fd = STDERR_FILENO + 1; fd < max; ++fd)
        if (fd != keep_a && fd != keep_b) close(fd);
}

bool rc_relay_start(rc_relay_client *client, rc_input *input, const char *mode) {
    char path[TGC_PATH_MAX];
    if (input->fd < 0 || !relay_path(path)) return false;
    bool is_usb = input->transport == RC_TRANSPORT_USB;
    const char *wire_mode = mode;
    if (is_usb) {
        if (strcmp(mode, RC_MODE_SEND) == 0) wire_mode = RC_MODE_USB_SEND;
        else if (strcmp(mode, RC_MODE_HOLD) == 0) wire_mode = RC_MODE_USB_HOLD;
    }
    char att[16], hci[16], conn[16], report[16];
    snprintf(att, sizeof att, "%d", input->fd);
    snprintf(hci, sizeof hci, "%d", is_usb ? -1 : input->hci_fd);
    snprintf(conn, sizeof conn, "%u", is_usb ? 0u : input->ble_conn_handle);
    snprintf(report, sizeof report, "%u", is_usb ? 0u : input->ble_report_handle);
    const char *id_arg = is_usb ? input->usb_path : input->mac;
    const char *const argv[] = {path, att, hci, conn, report, wire_mode, input->name, id_arg, NULL};

    /* Double fork: the relay belongs to init and its own session, like a menu app. */
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        (void)setsid();
        if (fork() != 0) _exit(0);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, STDIN_FILENO);
            dup2(nul, STDOUT_FILENO);
            dup2(nul, STDERR_FILENO);
        }
        close_other_fds(input->fd, input->hci_fd);
        (void)fcntl(input->fd, F_SETFD, 0);
        if (input->hci_fd >= 0) (void)fcntl(input->hci_fd, F_SETFD, 0);
        execv(path, (char *const *)argv);
        _exit(127);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}

    for (int i = 0; i < 40; ++i) {
        if (rc_relay_attach(client)) {
            tgc_log('I', APP, "Relay started");
            rc_detach(input);       /* the relay holds the link now */
            return true;
        }
        usleep(50000);
    }
    tgc_log('E', APP, "Relay did not start");
    return false;
}

bool rc_relay_query(rc_relay_client *client, rc_relay_status *status) {
    if (client->fd < 0) return false;
    char cmd = RC_RELAY_QUERY;
    if (send(client->fd, &cmd, 1, MSG_NOSIGNAL) != 1 ||
        recv(client->fd, status, sizeof *status, 0) != (ssize_t)sizeof *status ||
        status->magic != RC_RELAY_MAGIC) {
        rc_relay_release(client);
        return false;
    }
    if (status->count > RC_RELAY_SHOWN) status->count = RC_RELAY_SHOWN;
    status->name[sizeof status->name - 1] = status->mac[sizeof status->mac - 1] = '\0';
    return true;
}

bool rc_relay_stop(rc_relay_client *client, rc_input *input) {
    if (client->fd < 0) return false;
    /* A reconnect in progress finishes first (LE connect, pairing, GATT: a few seconds). */
    struct timeval tv = {.tv_sec = 10};
    (void)setsockopt(client->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char cmd = RC_RELAY_STOP;
    rc_relay_handback back = {0};
    char control[CMSG_SPACE(2 * sizeof(int))];
    struct iovec iov = {.iov_base = &back, .iov_len = sizeof back};
    struct msghdr msg = {.msg_iov = &iov, .msg_iovlen = 1,
                         .msg_control = control, .msg_controllen = sizeof control};
    bool ok = send(client->fd, &cmd, 1, MSG_NOSIGNAL) == 1 &&
              recvmsg(client->fd, &msg, MSG_CMSG_CLOEXEC) == (ssize_t)sizeof back &&
              back.magic == RC_RELAY_MAGIC;
    struct cmsghdr *c = ok ? CMSG_FIRSTHDR(&msg) : NULL;
    rc_relay_release(client);
    if (!ok || (msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))) return false;
    if (!c) {
        rc_close(input);
        return true;   /* Confirmed stop while the controller was disconnected. */
    }
    back.name[sizeof back.name - 1] = back.mac[sizeof back.mac - 1] = back.usb_path[sizeof back.usb_path - 1] = '\0';
    if (back.transport == RC_TRANSPORT_USB) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
            c->cmsg_len != CMSG_LEN(sizeof(int))) return false;
        int usb_fd = -1;
        memcpy(&usb_fd, CMSG_DATA(c), sizeof usb_fd);
        if (!rc_adopt_usb(input, usb_fd, back.name, back.usb_path)) {
            tgc_log('W', APP, "Relay stopped; handed-back USB device already gone");
            return true;   /* Relay confirmed stop; UI treats controller as disconnected. */
        }
        tgc_log('I', APP, "Relay stopped; USB controller handed back");
        return true;
    }
    if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
        c->cmsg_len != CMSG_LEN(2 * sizeof(int))) return false;
    int fds[2];
    memcpy(fds, CMSG_DATA(c), sizeof fds);
    rc_adopt(input, fds[0], fds[1], back.conn_handle, back.report_handle, back.name, back.mac);
    tgc_log('I', APP, "Relay stopped; controller handed back");
    return true;
}

void rc_relay_release(rc_relay_client *client) {
    if (client->fd >= 0) close(client->fd);
    client->fd = -1;
}
