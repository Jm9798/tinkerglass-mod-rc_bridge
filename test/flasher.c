/* SPDX-License-Identifier: AGPL-3.0-or-later */
#define main flasher_main
#include "../firmware/flasher/fast_flash.c"
#undef main
#include <assert.h>

static int fail, stage;
static const int stages[] = {7, 12, 8, 9, 9, 10};
static int mock(void *client, duss_msg_t *m, uint32_t timeout, void *buf, uint32_t *len) {
    (void)client;
    assert(stage < 6 && m->msg_id == (unsigned)stages[stage]);
    assert(timeout == ((m->msg_id == 7 || m->msg_id == 12 || m->msg_id == 8) ? 5000000u : 2000000u));
    duss_msg_t *reply = buf;
    *len = HDR + 6;
    reply->len = 6;
    reply->data[2] = 1;
    if (stage == fail) {
        if (stage == 1) reply->data[2] = 0;
        else return -1;
    } else ++stage;
    return 0;
}

int main(void) {
    api.send = mock;
    uint8_t data[120] = {0}, digest[16];
    assert(!verify_digest((const uint8_t *)"abc", 3, "900150983cd24fb0d6963f7d28e17f72", digest));
    assert(verify_digest(data, sizeof data, "900150983cd24fb0d6963f7d28e17f72", digest));
    assert(verify_digest(data, sizeof data, "bad", digest));
    for (fail = 0; fail <= 6; ++fail) {
        stage = 0;
        assert((transfer(data, sizeof data, digest) == 0) == (fail == 6));
        assert(stage == fail);
    }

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

    puts("Flasher digest, fail-stop stages, and zv902 hardware guard OK");
}
