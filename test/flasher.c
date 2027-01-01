/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <unistd.h>
#define usleep(n) ((void)0)
#define main flasher_main
#include "../firmware/flasher/fast_flash.c"
#undef main
#undef usleep
#include <assert.h>

static int fail, stage;
static uint16_t advertised = 108;
static unsigned ack_len = 3, missing_bytes;
static const int stages[] = {7, 12, 8, 9, 9, 10};
static int mock(void *client, duss_msg_t *m, uint32_t timeout, void *buf, uint32_t *len) {
    (void)client;
    assert(stage < 6 && m->msg_id == (unsigned)stages[stage]);
    assert(timeout == ((m->msg_id == 7 || m->msg_id == 12 || m->msg_id == 8) ? 5000000u : 2000000u));
    duss_msg_t *reply = buf;
    *len = HDR + 6;
    reply->len = 6;
    reply->data[2] = 1;
    if (m->msg_id == 8) {
        reply->len = ack_len;
        reply->data[1] = (uint8_t)advertised;
        reply->data[2] = (uint8_t)(advertised >> 8);
        *len = HDR + ack_len - missing_bytes;
    }
    if (m->msg_id == 9) {
        unsigned offset = (stage - 3) * advertised;
        unsigned count = stage == 3 ? advertised : 120 - offset;
        assert(m->len == count + 7 && m->data[5] == count && m->data[6] == 0);
        assert(m->data[1] == stage - 3);
        for (unsigned i = 0; i < count; ++i) assert(m->data[7 + i] == offset + i);
    }
    if (stage == fail) {
        if (stage == 1) reply->data[2] = 0;
        else return -1;
    } else ++stage;
    return 0;
}

int main(void) {
    api.send = mock;
    uint8_t data[120] = {0}, digest[16];
    for (unsigned i = 0; i < sizeof data; ++i) data[i] = i;
    assert(!verify_digest((const uint8_t *)"abc", 3, "900150983cd24fb0d6963f7d28e17f72", digest));
    assert(verify_digest(data, sizeof data, "900150983cd24fb0d6963f7d28e17f72", digest));
    assert(verify_digest(data, sizeof data, "bad", digest));
    for (fail = 0; fail <= 6; ++fail) {
        stage = 0;
        assert((transfer(data, sizeof data, digest) == 0) == (fail == 6));
        assert(stage == fail);
    }
    advertised = 64;
    stage = 0;
    assert(transfer(data, sizeof data, digest) == 0 && stage == 6);
    const uint16_t invalid[] = {0, 109, 0x0140, 65535};
    for (unsigned i = 0; i < sizeof invalid / sizeof invalid[0]; ++i) {
        advertised = invalid[i];
        stage = 0;
        assert(transfer(data, sizeof data, digest) != 0 && stage == 3);
    }
    advertised = 108;
    for (ack_len = 0; ack_len < 3; ++ack_len) {
        stage = 0;
        assert(transfer(data, sizeof data, digest) != 0 && stage == 3);
    }
    missing_bytes = 1;
    stage = 0;
    assert(transfer(data, sizeof data, digest) != 0 && stage == 3);

    /* Platform guard: allow Goggles 3 (zv902), block N3 (zv300) and unknown hardware. */
    char detected[48];
    assert(setenv("RC_TEST_DEVICE_PROP", "e3t_zv902", 1) == 0);
    assert(rc_platform_flash_allowed(detected, sizeof detected) && strcmp(detected, "zv902") == 0);
    assert(setenv("RC_TEST_DEVICE_PROP", "e3t_zv300", 1) == 0);
    assert(!rc_platform_flash_allowed(detected, sizeof detected) && strcmp(detected, "zv300") == 0);
    assert(setenv("RC_TEST_DEVICE_PROP", "other_board", 1) == 0);
    assert(!rc_platform_flash_allowed(detected, sizeof detected));
    assert(setenv("RC_TEST_DEVICE_PROP", "", 1) == 0);
    assert(!rc_platform_flash_allowed(detected, sizeof detected));

    /* Radio hardware version string guard: allow zv902 gfsk, block zv300 gfsk or other gfsk. */
    const uint8_t g3_ver[] = "\x00\x00" "zv902 gfsk v00\x00\x00\x00\x00\x00\x00\x54\x00\x00\x30";
    const uint8_t n3_ver[] = "\x00\x00" "zv300 gfsk v00\x00\x00\x00\x00\x00\x00\x2f\x07\x00\x30";
    const uint8_t unk_ver[] = "\x00\x00" "zv999 gfsk v00\x00\x00";
    const uint8_t rcbr_ver[] = "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00";
    assert(rc_radio_hw_allowed(g3_ver, sizeof g3_ver - 1));
    assert(!rc_radio_hw_allowed(n3_ver, sizeof n3_ver - 1));
    assert(!rc_radio_hw_allowed(unk_ver, sizeof unk_ver - 1));
    assert(rc_radio_hw_allowed(rcbr_ver, sizeof rcbr_ver - 1));

    uint8_t raw[HDR + sizeof g3_ver] = {0};
    duss_msg_t *reply = (duss_msg_t *)raw;
    reply->len = sizeof g3_ver - 1;
    memcpy(reply->data, g3_ver, reply->len);
    assert(valid_reply(reply, reply->len, sizeof raw));
    assert(valid_reply(reply, HDR + reply->len, sizeof raw));
    assert(!valid_reply(reply, reply->len - 1, sizeof raw));
    assert(!valid_reply(reply, HDR + reply->len - 1, sizeof raw));
    assert(!valid_reply(reply, reply->len, HDR + reply->len - 1));
    assert(!valid_reply(reply, reply->len, HDR - 1));
    assert(!valid_reply(reply, UINT32_MAX, sizeof raw));
    char ver[24];
    assert(stock_version(reply, ver) && !strcmp(ver, "48.00.00.84"));
    reply->len = 25;
    assert(!stock_version(reply, ver));
    reply->len = 26;
    memset(reply->data + 22, 0, 4);
    assert(!stock_version(reply, ver));
    memcpy(reply->data + 22, "\x01\x00\x00\x01", 4);
    assert(!stock_version(reply, ver));
    puts("Flasher digest, block negotiation, stop conditions, stock version and G3 guard OK");
}
