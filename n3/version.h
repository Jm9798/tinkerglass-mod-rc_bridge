// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef RC_N3_VERSION_H
#define RC_N3_VERSION_H

#include "../firmware/flasher/duss_client.h"
#include "../src/shared/platform_guard.h"

static bool n3_device(void) {
    char platform[48];
    return rc_detect_device_platform(platform, sizeof platform) && !strcmp(platform, "zv300");
}

/* One stock get_version. No RCBR probe or fallback for a silent radio. */
static bool n3_version(char version[24], char detail[128]) {
    uint8_t buf[HDR] = {0}, resp[HDR + 64] = {0};
    uint32_t received = sizeof resp;
    duss_msg_t *m = (duss_msg_t *)buf, *reply = (duss_msg_t *)resp;
    version[0] = 0;
    if (!n3_device()) {
        snprintf(detail, 128, "Goggles model check failed. No radio query sent.");
        return false;
    }
    m->msg_id = 1;
    m->dst_host = GFSK;
    m->attrib = NEED_ACK | SEQ_ATTR;
    m->seq = g_seq++;
    int result = api.send(g_cl, m, 1000000, resp, &received);
    if (result) {
        snprintf(detail, 128, "DUSS get_version failed with code %d.", result);
        return false;
    }
    if (!valid_reply(reply, received, sizeof resp)) {
        snprintf(detail, 128, "Invalid DUSS length. Received %u bytes, header %u, declared payload %u.",
                 received, HDR, reply->len);
        return false;
    }
    if (reply->data[0]) {
        snprintf(detail, 128, "Radio returned status 0x%02x for get_version (%u bytes).",
                 reply->data[0], reply->len);
        return false;
    }
    if (reply->len < 26) {
        snprintf(detail, 128, "Short radio reply. Expected at least 26 bytes, got %u.", reply->len);
        return false;
    }
    if (memcmp(reply->data + 2, "zv300 gfsk v00", sizeof "zv300 gfsk v00")) {
        char hw[17] = {0};
        for (size_t i = 0; i < 16 && reply->data[i+2]; ++i) {
            uint8_t c = reply->data[i+2];
            hw[i] = (c >= 32 && c <= 126) ? (char)c : '?';
        }
        snprintf(detail, 128, "Unexpected radio ID '%s'. Expected 'zv300 gfsk v00'.", hw);
        return false;
    }
    const uint8_t *v = reply->data + 22;
    if (!(v[0] | v[1] | v[2] | v[3])) {
        snprintf(detail, 128, "N3 radio returned a zero application version.");
        return false;
    }
    snprintf(version, 24, "%02u.%02u.%02u.%02u", v[3], v[2], v[1], v[0]);
    snprintf(detail, 128, "zv300 gfsk v00 on %s. Received %u bytes, payload %u.",
             version, received, reply->len);
    return true;
}

#endif
