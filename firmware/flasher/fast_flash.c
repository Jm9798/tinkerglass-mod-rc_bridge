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
#include "../../src/shared/platform_guard.h"

#define HDR 0x14
#define NEED_ACK 0x0040
#define SEQ_ATTR 0x1000
#define SKETCH_SZ 0xd0
#define RT_SZ 0x810
#define A1_SZ 0x778
#define A2_SZ 0x3bc
#define HOST_TEST_DIAG 0x1e07
#define GFSK 0x0e03
enum { MAX_BLOCK = 108, BAD_NEGOTIATION = -2 };

typedef struct __attribute__((packed)) {
    uint32_t msg_id; uint16_t dst_machine; uint16_t dst_host;
    uint16_t attrib; uint16_t _p0; uint16_t seq; uint16_t _p1;
    uint32_t len; uint8_t data[];
} duss_msg_t;

static struct {
    int (*sk_init)(void*);
    const char *(*cfg_name)(void);
    int (*rt_create)(const char*,const char*,const char*,uint16_t*,void*);
    void (*rt_destroy)(void*);
    int (*cl_create)(void*,uint16_t,void*,void*,void*,void**);
    int (*cl_start)(void*);
    int (*send)(void*,duss_msg_t*,uint32_t,void*,uint32_t*);
} api;
static void *g_cl; static uint16_t g_seq;

static int load(void){
    void*h=dlopen("libduml_frwk.so",RTLD_NOW|RTLD_GLOBAL);
    if(!h){fprintf(stderr,"dlopen %s\n",dlerror());return -1;}
#define L(f,n) do{*(void**)&api.f=dlsym(h,n); if(!api.f){fprintf(stderr,"miss %s\n",n);return -1;}}while(0)
    L(sk_init,"duss_sketch_initialize");
    L(cfg_name,"duss_sketch_get_config_file_name");
    L(rt_create,"duss_mb_create_route_table");
    L(rt_destroy,"duss_mb_destroy_route_table");
    L(cl_create,"duss_event_create_client");
    L(cl_start,"duss_event_start_client");
    L(send,"duss_event_send_sync_v2");
    return 0;
}
static int init_duss(void){
    if(load()<0) return -1;
    static uint8_t sk[SKETCH_SZ]; const char*cfg=api.cfg_name();
    memset(sk,0,sizeof sk);
    *(uint64_t*)(sk+0)=5; *(uint32_t*)(sk+8)=0x100;
    *(const char**)(sk+0xa8)=cfg; sk[0xbc]=1;
    struct sigaction t,i,g;
    sigaction(SIGTERM,NULL,&t);sigaction(SIGINT,NULL,&i);sigaction(SIGHUP,NULL,&g);
    int r=api.sk_init(sk);
    sigaction(SIGTERM,&t,NULL);sigaction(SIGINT,&i,NULL);sigaction(SIGHUP,&g,NULL);
    if(r){fprintf(stderr,"sk_init %d\n",r);return -1;}
    static uint8_t rt[RT_SZ],a1[A1_SZ],a2[A2_SZ]; uint16_t host=0; memset(rt,0,sizeof rt);
    r=api.rt_create(cfg,"test","diag",&host,rt);
    if(r){fprintf(stderr,"rt %d\n",r);return -1;}
    r=api.cl_create(rt,host,a1,a2,NULL,&g_cl);
    if(!r) r=api.cl_start(g_cl);
    api.rt_destroy(rt);
    if(r){fprintf(stderr,"client %d (host0x%x)\n",r,host);return -1;}
    return 0;
}
static int valid_reply(const duss_msg_t *reply, uint32_t received, size_t capacity) {
    return received >= HDR && received <= capacity &&
           reply->len > 0 && reply->len <= received - HDR;
}

static int cmd1(uint8_t id, const uint8_t *d, uint32_t len, uint16_t *block_size) {
    uint8_t buf[HDR+256],resp[HDR+1024]; uint32_t rl=sizeof resp;
    if (len > sizeof buf - HDR) return -1;
    duss_msg_t*m=(duss_msg_t*)buf; memset(buf,0,sizeof buf);
    m->msg_id=id; m->dst_host=GFSK; m->attrib=NEED_ACK|SEQ_ATTR; m->seq=g_seq++; m->len=len;
    if(len) memcpy(m->data,d,len);
    memset(resp,0,sizeof resp);
    uint32_t timeout_us = (id == 0x07 || id == 0x0c || id == 0x08) ? 5000000u : 2000000u;
    int r=api.send(g_cl,m,timeout_us,resp,&rl);
    if(r) return -1;
    duss_msg_t*rm=(duss_msg_t*)resp;
    if (!valid_reply(rm, rl, sizeof resp)) return id == 0x08 ? BAD_NEGOTIATION : -1;
    if (rm->data[0] != 0) return rm->data[0];
    /* Captured loader status payload: 00 10 01 00 00 00. */
    if (id == 0x0c && (rm->len < 6 || !(rm->data[2] & 1u))) return -1;
    if (id == 0x08) {
        /* V1 accept reply starts with status and a little-endian uint16 count.
         * A different count changes every subsequent sequence-to-offset mapping. */
        if (!block_size || rm->len < 3) return BAD_NEGOTIATION;
        uint16_t count = rm->data[1] | ((uint16_t)rm->data[2] << 8);
        if (!count || count > MAX_BLOCK) return BAD_NEGOTIATION;
        *block_size = count;
    }
    return 0;
}
static int cmd(uint8_t id, const uint8_t *data, uint32_t len, uint16_t *block_size) {
    for (int attempt = 0; attempt < 6; ++attempt) {
        int result = cmd1(id, data, len, block_size);
        if (result == BAD_NEGOTIATION) {
            fprintf(stderr, "Invalid 0x08 reply or unsupported block size (expected 1..%u)\n", MAX_BLOCK);
            return -1;
        }
        usleep(40000);
        if (result == 0) return 0;
    }
    fprintf(stderr, "No confirmation for stage 0x%02x\n", id);
    return -1;
}

static int transfer(const uint8_t *fw, uint32_t size, const uint8_t digest[16]) {
    uint8_t request[9] = {1}, status = 0, accept[13] = {0};
    memcpy(accept + 1, &size, sizeof size);
    accept[11] = 1;
    uint16_t block_size = 0;
    if (cmd(0x07, request, sizeof request, NULL) || cmd(0x0c, &status, 1, NULL) ||
        cmd(0x08, accept, sizeof accept, &block_size)) return 2;
    fprintf(stderr, "Negotiated %u-byte radio blocks\n", block_size);

    uint32_t seq = 0;
    for (uint32_t off = 0; off < size; ++seq) {
        uint16_t count = size - off > block_size ? block_size : (uint16_t)(size - off);
        uint8_t block[7 + MAX_BLOCK] = {0};
        memcpy(block + 1, &seq, sizeof seq);
        memcpy(block + 5, &count, sizeof count);
        memcpy(block + 7, fw + off, count);
        if (cmd(0x09, block, 7 + count, NULL)) {
            fprintf(stderr, "Unconfirmed block %u at offset %u\n", seq, off);
            return 2;
        }
        off += count;
    }
    uint8_t complete[17] = {0};
    memcpy(complete + 1, digest, 16);
    return cmd(0x0a, complete, sizeof complete, NULL) ? 2 : 0;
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
        if (init_duss() < 0) return 1;
        return probe_firmware();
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
    if (init_duss() < 0) return 1;
    if (verify_radio_hardware() < 0) return 1;
    request_custom_dfu();
    int result = transfer(fw, (uint32_t)size, digest);
    if (!result) puts("Transfer accepted. Power-cycle goggles and verify the running version.");
    return result;
}
