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
    puts("Flasher digest and fail-stop stages OK");
}
