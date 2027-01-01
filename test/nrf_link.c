/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include "../src/shared/nrf_link.c"

void tgc_log(char level, const char *component, const char *fmt, ...) {
    (void)level; (void)component; (void)fmt;
}

static uint8_t frame[13];
static enum { VALID, TIMEOUT, TRUNCATED, WRONG_VERSION } response;

/* Simulate a competing bind after the preflight check, during client setup. */
static int contender = -1;
static bool fail_create;
static int mock_init(void *sk) { (void)sk; return 0; }
static const char *mock_cfg(void) { return "test"; }
static int mock_route(const char *cfg, const char *app, const char *name, uint16_t *host, void *rt) {
    (void)cfg; (void)app; (void)name; (void)rt;
    *host = RC_DIAG_HOST;
    return 0;
}
static void mock_destroy(void *rt) { (void)rt; }
static int fail_client(void) {
    if (contender >= 0)
        assert(bind(contender, (const struct sockaddr *)&rc_diag_addr, RC_DIAG_LEN) == 0);
    return -1;
}
static int mock_create(void *rt, uint16_t host, void *a, void *b, void *ctx, void **client) {
    (void)rt; (void)host; (void)a; (void)b; (void)ctx;
    if (fail_create) return fail_client();
    *client = &api;
    return 0;
}
static int mock_start(void *client) { assert(client == &api); return fail_client(); }

static void test_client_failure(void) {
    g_loaded = true;
    api.sk_init = mock_init;
    api.cfg_name = mock_cfg;
    api.rt_create = mock_route;
    api.rt_destroy = mock_destroy;
    api.cl_create = mock_create;
    api.cl_start = mock_start;
    for (int i = 0; i < 2; ++i) {
        rc_nrf_link link;
        fail_create = i == 0;
        assert(!rc_nrf_link_open(&link) && link.diag == RC_DIAG_ERROR);
        contender = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        assert(contender >= 0);
        assert(!rc_nrf_link_open(&link) && link.diag == RC_DIAG_BUSY);
        assert(!link.ready && !g_duss_client);
        close(contender);
        contender = -1;
    }
}

static int mock_send(void *client, duss_msg_t *request, uint32_t timeout,
                     void *response_buf, uint32_t *size) {
    (void)client; (void)timeout;
    assert(request->msg_id >> 16 == RC_CMD_SET);
    assert(request->dst_host == 0x0600u);
    switch (request->msg_id & 0xffffu) {
    case RC_CID_STICK:
        assert(request->len == sizeof frame);
        assert(memcmp(request->data, frame, sizeof frame) == 0);
        return 0;
    case RC_CID_KEEPALIVE:
        assert(request->len == 0);
        return 0;
    case RC_CID_PROBE: {
        assert(request->len == 0 && (request->attrib & 0x0040u));
        if (response == TIMEOUT) return -1;
        duss_msg_t *reply = response_buf;
        reply->len = response == TRUNCATED ? (sizeof RC_PROBE_PREFIX - 1) : (sizeof RC_PROBE_REPLY - 1);
        memcpy(reply->data, RC_PROBE_REPLY, reply->len);
#ifdef RC_N3_CUSTOM
        if (response == WRONG_VERSION) ++reply->data[reply->len - 1];
#else
        if (response == WRONG_VERSION) ++reply->data[0];
#endif
        *size = reply->len;
        return 0;
    }
    default:
        assert(0);
        return -1;
    }
}

int main(void) {
    rc_nrf_link link = {.ready = true};
    api.send = mock_send;
    for (unsigned i = 0; i < sizeof frame; ++i) frame[i] = (uint8_t)(i + 1);
#ifdef RC_N3_CUSTOM
    assert(!rc_nrf_link_send(&link, frame));
    assert(rc_nrf_link_probe(&link));
#endif
    assert(rc_nrf_link_send(&link, frame));
    assert(rc_nrf_link_keepalive(&link));
    assert(!send_cmd(&link, RC_CID_STICK, frame, sizeof frame + 1));
    assert(rc_nrf_link_probe(&link) && strcmp(link.version, RC_PROBE_REPLY) == 0);
    for (response = TIMEOUT; response <= WRONG_VERSION; ++response) {
        assert(!rc_nrf_link_probe(&link));
#ifdef RC_N3_CUSTOM
        assert(!rc_nrf_link_send(&link, frame));
#endif
    }
    test_client_failure();
    /* Reopening a cached client must not mistake our own socket for a conflict. */
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0 && bind(fd, (const struct sockaddr *)&rc_diag_addr, RC_DIAG_LEN) == 0);
    assert(!rc_nrf_link_open(&link) && link.diag == RC_DIAG_BUSY);
    g_duss_client = &api;
    assert(rc_nrf_link_open(&link) && link.diag == RC_DIAG_OK && link.client == &api);
    close(fd);
    puts("RC message bounds, firmware probe and client setup conflicts OK");
}
