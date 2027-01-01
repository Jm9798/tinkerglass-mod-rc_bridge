// SPDX-License-Identifier: AGPL-3.0-or-later
#ifndef RC_DUSS_CLIENT_H
#define RC_DUSS_CLIENT_H

#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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
    if (host != HOST_TEST_DIAG) {
        fprintf(stderr, "Unexpected test/diag host 0x%04x\n", host);
        api.rt_destroy(rt);
        return -1;
    }
    r=api.cl_create(rt,host,a1,a2,NULL,&g_cl);
    if(!r) r=api.cl_start(g_cl);
    api.rt_destroy(rt);
    if(r){fprintf(stderr,"client %d (host0x%x)\n",r,host);return -1;}
    return 0;
}
/* On N3 build 29024, duss_event_send_sync_v2 takes full buffer capacity
 * but returns payload bytes only. Also support the full-frame count used
 * by the original G3 tests. In either case the header must fit too. */
static int valid_reply(const duss_msg_t *reply, uint32_t received, size_t capacity) {
    if (capacity < HDR || !reply->len || reply->len > capacity - HDR) return 0;
    return received == reply->len ||
           (received >= HDR && received - HDR == reply->len);
}

#endif
