// SPDX-License-Identifier: AGPL-3.0-or-later
//
// Host->firmware diagnostic tool. Sends private DUML frames (cmd_set
// RC_CMD_SET=0x40: STICK 0x01 / KEEPALIVE 0x02 / PROBE 0x03 / REFLASH 0xFE)
// addressed to dst_host 0x0600 so gfsk forwards them to the nRF over SPI.
//
// Usage: rc_inject <stick|keepalive|reflash> [dst_host_hex] [--loop_hz N]
//   reflash   -> enter DFU bootloader.
//   keepalive -> send idle keepalive frame.
//   stick     -> 13-byte test ramp payload.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <dlfcn.h>
#include <signal.h>
#include <unistd.h>

#define NEED_ACK 0x0040u
#define SEQ_ATTR 0x1000u
#define SKETCH_SZ 0xd0
#define RT_SZ 0x810
#define A1_SZ 0x778
#define A2_SZ 0x3bc
#include "../rc_commands.h"

// Default forward target from dji.json: rc:0 (0x0600) routes to vt_gnd:3 (gfsk 0x0e03),
// which forwards any dst != its own 0x0e03 to the nRF over MISO.
#define DEFAULT_DST 0x0600u

typedef struct __attribute__((packed)) {
    uint32_t msg_id; uint16_t dst_machine, dst_host, attrib, _p0, seq, _p1;
    uint32_t len; uint8_t data[];
} duss_msg_t;

static struct {
    int (*sk_init)(void*);
    const char *(*cfg_name)(void);
    int (*rt_create)(const char*, const char*, const char*, uint16_t*, void*);
    void (*rt_destroy)(void*);
    int (*cl_create)(void*, uint16_t, void*, void*, void*, void**);
    int (*cl_start)(void*);
    int (*send)(void*, duss_msg_t*, uint32_t, void*, uint32_t*);
} api;
static void *g_cl; static uint16_t g_seq;

static int load(void) {
    void *h = dlopen("libduml_frwk.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) { fprintf(stderr, "dlopen %s\n", dlerror()); return -1; }
#define L(f,n) do{*(void**)&api.f=dlsym(h,n); if(!api.f){fprintf(stderr,"miss %s\n",n);return -1;}}while(0)
    L(sk_init, "duss_sketch_initialize");
    L(cfg_name, "duss_sketch_get_config_file_name");
    L(rt_create, "duss_mb_create_route_table");
    L(rt_destroy, "duss_mb_destroy_route_table");
    L(cl_create, "duss_event_create_client");
    L(cl_start, "duss_event_start_client");
    L(send, "duss_event_send_sync_v2");
    return 0;
}

static int init_duss(void) {
    if (load() < 0) return -1;
    static uint8_t sk[SKETCH_SZ]; const char *cfg = api.cfg_name();
    memset(sk, 0, sizeof sk);
    *(uint64_t*)(sk + 0) = 5; *(uint32_t*)(sk + 8) = 0x100;
    *(const char**)(sk + 0xa8) = cfg; sk[0xbc] = 1;
    struct sigaction t, in, g;
    sigaction(SIGTERM, NULL, &t); sigaction(SIGINT, NULL, &in); sigaction(SIGHUP, NULL, &g);
    int r = api.sk_init(sk);
    sigaction(SIGTERM, &t, NULL); sigaction(SIGINT, &in, NULL); sigaction(SIGHUP, &g, NULL);
    if (r) { fprintf(stderr, "sk_init %d\n", r); return -1; }
    static uint8_t rt[RT_SZ], a1[A1_SZ], a2[A2_SZ]; uint16_t host = 0; memset(rt, 0, sizeof rt);
    r = api.rt_create(cfg, "test", "diag", &host, rt);
    if (r) { fprintf(stderr, "rt %d\n", r); return -1; }
    r = api.cl_create(rt, host, a1, a2, NULL, &g_cl);
    if (!r) r = api.cl_start(g_cl);
    api.rt_destroy(rt);
    if (r) { fprintf(stderr, "client %d\n", r); return -1; }
    return 0;
}

static int send_cmd(uint16_t dst, uint8_t cmd_set, uint8_t cmd_id,
                    const uint8_t *payload, uint32_t plen) {
    uint8_t buf[64], resp[256]; uint32_t rl = sizeof resp;
    duss_msg_t *m = (duss_msg_t*)buf; memset(buf, 0, sizeof buf);
    m->msg_id = RC_DUSS_ID(cmd_set, cmd_id);
    m->dst_host = dst;
    m->attrib = SEQ_ATTR;          // fire-and-forget; no ACK from a forwarded msg
    m->seq = g_seq++;
    m->len = plen;
    if (plen) memcpy(m->data, payload, plen);
    return api.send(g_cl, m, 200000, resp, &rl);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <stick|keepalive|reflash> [dst_hex] [--loop_hz N]\n", argv[0]); return 1; }
    uint16_t dst = DEFAULT_DST;
    int loop_hz = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--loop_hz") && i + 1 < argc) loop_hz = atoi(argv[++i]);
        else dst = (uint16_t)strtoul(argv[i], NULL, 16);
    }
    if (init_duss() < 0) return 1;

    uint8_t cid, payload[13]; uint32_t plen = 0;
    if (!strcmp(argv[1], "reflash"))        { cid = RC_CID_REFLASH; }
    else if (!strcmp(argv[1], "keepalive")) { cid = RC_CID_KEEPALIVE; }
    else if (!strcmp(argv[1], "stick")) {
        cid = RC_CID_STICK; plen = 13;
        for (int i = 0; i < 13; i++) payload[i] = (uint8_t)(i * 17);   // test ramp
    } else { fprintf(stderr, "unknown cmd %s\n", argv[1]); return 1; }

    printf("send %s to dst 0x%04x (cmd_set 0x%02x cmd_id 0x%02x)\n", argv[1], dst, RC_CMD_SET, cid);
    do {
        int r = send_cmd(dst, RC_CMD_SET, cid, payload, plen);
        if (r) { fprintf(stderr, "submission failed (%d)\n", r); return 1; }
        if (loop_hz > 0) usleep(1000000 / loop_hz);
        else puts("Submitted; target state unconfirmed.");
    } while (loop_hz);
    return 0;
}
