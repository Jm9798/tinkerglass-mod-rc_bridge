// SPDX-License-Identifier: AGPL-3.0-or-later
// Fast nRF flasher: opens one DUML connection and streams the firmware in negotiated
// blocks to gfsk host 0x0e03 (request_upgrade 0x07, check_status 0x0c, accept 0x08,
// transfer 0x09, complete 0x0a + md5).
// Based on TinkerGlass device/core/hub/mcu_duss.c + duss.h.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <strings.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <dlfcn.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include "../rc_commands.h"
#include "../../src/shared/duss_diag.h"
#include "../../src/shared/platform_guard.h"

#include "radio_transfer.h"

static int open_diag(void) {
    rc_diag_status status = rc_diag_check();
    if (status == RC_DIAG_OK) {
        int result = init_duss();
        status = rc_diag_verify_owner();
        if (result < 0 && status != RC_DIAG_BUSY) status = RC_DIAG_ERROR;
    }
    if (status != RC_DIAG_OK)
        fprintf(stderr, "%s. No radio commands sent.\n", rc_diag_problem(status));
    return status;
}

/* Hash the actual in-memory bytes before requesting any change from the radio. */
static int verify_digest(const uint8_t *fw, size_t size, const char *hex, uint8_t digest[16]) {
    if (strlen(hex) != 32 || strspn(hex, "0123456789abcdefABCDEF") != 32) return -1;
    for (int i = 0; i < 16; ++i)
        if (sscanf(hex + 2*i, "%2hhx", &digest[i]) != 1) return -1;
    int input[2], output[2];
    if (pipe(input)) return -1;
    if (pipe(output)) { close(input[0]); close(input[1]); return -1; }
    pid_t child = fork();
    if (child == 0) {
        close(input[1]);
        close(output[0]);
        if (dup2(input[0], 0) < 0 || dup2(output[1], 1) < 0) _exit(127);
        close(input[0]);
        close(output[1]);
        execlp("md5sum", "md5sum", (char *)NULL);
        _exit(127);
    }
    close(input[0]);
    close(output[1]);
    size_t off = 0;
    while (child > 0 && off < size) {
        ssize_t sent = write(input[1], fw + off, size - off);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) break;
        off += (size_t)sent;
    }
    close(input[1]);
    char actual[32];
    ssize_t got = read(output[0], actual, sizeof actual);
    close(output[0]);
    int state;
    if (child < 0) return -1;
    while (waitpid(child, &state, 0) < 0) if (errno != EINTR) return -1;
    return off == size && WIFEXITED(state) && !WEXITSTATUS(state) &&
           got == 32 && !strncasecmp(actual, hex, 32) ? 0 : -1;
}

static int stock_version(const duss_msg_t *rm, char version[24]) {
    static const uint8_t custom_ver[4] = {RC_VER_B0, RC_VER_B1, RC_VER_B2, RC_VER_B3};
    if (rm->len < 26 || rm->data[0] != 0) return 0;
    const uint8_t *v = rm->data + 22;
    if (!(v[0] | v[1] | v[2] | v[3]) || !memcmp(v, custom_ver, 4)) return 0;
    snprintf(version, 24, "%02u.%02u.%02u.%02u", v[3], v[2], v[1], v[0]);
    return 1;
}

/* Return 0 for custom, 2 for stock (both with a version), 1 for no valid reply. */
static int probe_firmware(void) {
    uint8_t buf[HDR] = {0}, resp[HDR + 64] = {0};
    uint32_t rl = sizeof resp;
    duss_msg_t *m = (duss_msg_t *)buf;
    m->msg_id = RC_DUSS_ID(RC_CMD_SET, RC_CID_PROBE);
    m->dst_host = 0x0600u;
    m->attrib = NEED_ACK | SEQ_ATTR;
    m->seq = g_seq++;
    if (api.send(g_cl, m, 1000000, resp, &rl) == 0) {
        duss_msg_t *rm = (duss_msg_t *)resp;
        size_t pfx = sizeof RC_PROBE_PREFIX - 1;
        if (valid_reply(rm, rl, sizeof resp) && rm->len >= pfx + 1 && rm->len <= 20 &&
            memcmp(rm->data, RC_PROBE_PREFIX, pfx) == 0 &&
            !memchr(rm->data, 0, rm->len) && !memchr(rm->data, '\n', rm->len) &&
            !memchr(rm->data, '\r', rm->len)) {
            char ver[24] = {0};
            memcpy(ver, rm->data, rm->len);
            puts(ver);
            return 0;
        }
    }
    /* Not custom firmware: query stock get_version (0x00/0x01 -> gfsk 0x0e03). Stock app
     * populates non-zero version bytes at resp.data[22..25] (e.g. 48.00.00.84). */
    memset(buf, 0, sizeof buf);
    memset(resp, 0, sizeof resp);
    rl = sizeof resp;
    m->msg_id = 0x01u;
    m->dst_host = GFSK;
    m->attrib = NEED_ACK | SEQ_ATTR;
    m->seq = g_seq++;
    if (api.send(g_cl, m, 1000000, resp, &rl) == 0) {
        duss_msg_t *rm = (duss_msg_t *)resp;
        char version[24];
        /* Preserve standalone read-only probes on other boards. A G3 must
         * never confirm a version from a different radio model. */
        if (valid_reply(rm, rl, sizeof resp) && stock_version(rm, version) &&
            (!rc_platform_flash_allowed(NULL, 0) || rc_radio_hw_allowed(rm->data, rm->len))) {
            printf("Stock %s\n", version);
            return 2;
        }
    }
    return 1;
}

/* Query stock get_version (0x00/0x01 -> gfsk 0x0e03) to block flashing if the
 * radio itself identifies as unsupported hardware (e.g. "zv300 gfsk v00" on N3). */
static int verify_radio_hardware(void) {
    uint8_t buf[HDR] = {0}, resp[HDR + 64] = {0};
    uint32_t rl = sizeof resp;
    duss_msg_t *m = (duss_msg_t *)buf;
    m->msg_id = 0x01u;
    m->dst_host = GFSK;
    m->attrib = NEED_ACK | SEQ_ATTR;
    m->seq = g_seq++;
    if (api.send(g_cl, m, 1000000, resp, &rl) == 0) {
        duss_msg_t *rm = (duss_msg_t *)resp;
        if (rm->len > 0 && rm->len <= sizeof resp - HDR &&
            !rc_radio_hw_allowed(rm->data, rm->len)) {
            fprintf(stderr, "Unsupported radio hardware detected (only zv902 Goggles 3 is supported); refusing to flash\n");
            return -1;
        }
    }
    return 0;
}

static void request_custom_dfu(void) {
    uint8_t buf[HDR] = {0}, resp[HDR + 64] = {0};
    uint32_t rl = sizeof resp;
    duss_msg_t *m = (duss_msg_t *)buf;
    m->msg_id = RC_DUSS_ID(RC_CMD_SET, RC_CID_REFLASH);
    m->dst_host = 0x0600u;
    m->attrib = SEQ_ATTR;
    m->seq = g_seq++;
    (void)api.send(g_cl, m, 200000, resp, &rl);
    usleep(1500000);
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--probe") == 0) {
        int status = open_diag();
        return status ? status : probe_firmware();
    }
    if (argc != 3) return 1;
    char detected[48] = {0};
    if (!rc_platform_flash_allowed(detected, sizeof detected)) {
        fprintf(stderr, "Unsupported goggles hardware '%s' (only zv902 Goggles 3 is supported); refusing to flash\n",
                detected);
        return 1;
    }
    static uint8_t fw[0x22000];
    FILE *file = fopen(argv[1], "rb");
    if (!file) return 1;
    size_t size = fread(fw, 1, sizeof fw, file);
    int valid = size >= 8 && fgetc(file) == EOF && !ferror(file);
    fclose(file);
    uint8_t digest[16];
    signal(SIGPIPE, SIG_IGN);
    if (!valid || verify_digest(fw, size, argv[2], digest)) {
        fprintf(stderr, "Invalid image size or MD5 verification failed\n");
        return 1;
    }
    int status = open_diag();
    if (status) return status;
    if (verify_radio_hardware() < 0) return 1;
    request_custom_dfu();
    int result = transfer(fw, (uint32_t)size, digest);
    if (!result) puts("Transfer accepted. Power-cycle goggles and verify the running version.");
    return result;
}
