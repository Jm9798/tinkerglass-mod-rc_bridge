/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "nrf_link.h"
#include "../../firmware/rc_commands.h"
#include <stddef.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tgc.h"
#ifdef RC_N3_CUSTOM
#include "../../n3/target.h"
#endif

#define NRF_SEQ_ATTR 0x1000u
#define SKETCH_SZ 0xd0
#define RT_SZ 0x810
#define A1_SZ 0x778
#define A2_SZ 0x3bc
/* dji.json routes rc:0 (0x0600) to vt_gnd:3 (gfsk 0x0e03), which forwards non-self dst to nRF. */
#define NRF_FWD_DST 0x0600u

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
static bool g_loaded;
static void *g_duss_client;

static bool load_api(void) {
    if (g_loaded) return true;
    void *h = dlopen("libduml_frwk.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) { tgc_log('E', "rc_bridge", "nrf_link: dlopen %s", dlerror()); return false; }
#define L(f,n) do{*(void**)&api.f=dlsym(h,n); if(!api.f){tgc_log('E',"rc_bridge","nrf_link: miss %s",n);return false;}}while(0)
    L(sk_init, "duss_sketch_initialize");
    L(cfg_name, "duss_sketch_get_config_file_name");
    L(rt_create, "duss_mb_create_route_table");
    L(rt_destroy, "duss_mb_destroy_route_table");
    L(cl_create, "duss_event_create_client");
    L(cl_start, "duss_event_start_client");
    L(send, "duss_event_send_sync_v2");
#undef L
    g_loaded = true;
    return true;
}

bool rc_nrf_link_open(rc_nrf_link *link) {
    memset(link, 0, sizeof *link);
#ifdef RC_N3_CUSTOM
    if (!n3_device()) return false;
#endif
    if (g_duss_client) {
        link->client = g_duss_client;
        link->ready = true;
        return true;
    }
    link->diag = rc_diag_check();
    if (link->diag != RC_DIAG_OK) {
        tgc_log('W', "rc_bridge", "nrf_link: %s", rc_diag_problem(link->diag));
        return false;
    }
    if (!load_api()) return false;
    static uint8_t sk[SKETCH_SZ]; const char *cfg = api.cfg_name();
    memset(sk, 0, sizeof sk);
    *(uint64_t*)(sk + 0) = 5; *(uint32_t*)(sk + 8) = 0x100;
    *(const char**)(sk + 0xa8) = cfg; sk[0xbc] = 1;
    /* sk_init installs signal handlers; save/restore so the relay keeps its own. */
    struct sigaction t, in, g;
    sigaction(SIGTERM, NULL, &t); sigaction(SIGINT, NULL, &in); sigaction(SIGHUP, NULL, &g);
    int r = api.sk_init(sk);
    sigaction(SIGTERM, &t, NULL); sigaction(SIGINT, &in, NULL); sigaction(SIGHUP, &g, NULL);
    if (r) { tgc_log('E', "rc_bridge", "nrf_link: sk_init %d", r); return false; }
    static uint8_t rt[RT_SZ], a1[A1_SZ], a2[A2_SZ]; uint16_t host = 0; memset(rt, 0, sizeof rt);
    r = api.rt_create(cfg, "test", "diag", &host, rt);
    if (r) { tgc_log('E', "rc_bridge", "nrf_link: route %d", r); return false; }
    if (host != RC_DIAG_HOST) {
        api.rt_destroy(rt);
        link->diag = RC_DIAG_ERROR;
        tgc_log('E', "rc_bridge", "nrf_link: unexpected test/diag host 0x%04x", host);
        return false;
    }
    void *cl = NULL;
    r = api.cl_create(rt, host, a1, a2, NULL, &cl);
    if (!r) r = api.cl_start(cl);
    api.rt_destroy(rt);
    if (r) {
        /* Another app may have claimed test/diag since the initial check.
         * Stop this takeover even if the address has already been released. */
        link->diag = rc_diag_check() == RC_DIAG_BUSY ? RC_DIAG_BUSY : RC_DIAG_ERROR;
        tgc_log('E', "rc_bridge", "nrf_link: client %d, %s", r, rc_diag_problem(link->diag));
        return false;
    }
    link->diag = rc_diag_verify_owner();
    if (link->diag != RC_DIAG_OK) {
        tgc_log('W', "rc_bridge", "nrf_link: %s", rc_diag_problem(link->diag));
        return false;
    }
    g_duss_client = cl;
    link->client = cl;
    link->ready = true;
    return true;
}

static bool send_cmd(rc_nrf_link *link, uint8_t cmd_id, const uint8_t *payload, uint32_t plen) {
    enum { MAX_PAYLOAD = 13 };
    if (!link->ready || plen > MAX_PAYLOAD || (plen && !payload)) return false;
#ifdef RC_N3_CUSTOM
    if (cmd_id == RC_CID_PROBE) link->version[0] = 0;
    else if (strcmp(link->version, RC_PROBE_REPLY)) return false;
#endif
    uint8_t buf[offsetof(duss_msg_t, data) + MAX_PAYLOAD], resp[64] = {0};
    uint32_t rl = sizeof resp;
    duss_msg_t *m = (duss_msg_t*)buf; memset(buf, 0, sizeof buf);
    m->msg_id = RC_DUSS_ID(RC_CMD_SET, cmd_id);  /* DUSS_MSG_ID in core/hub/duss.h */
    m->dst_host = NRF_FWD_DST;
    m->attrib = NRF_SEQ_ATTR;
    if (cmd_id == RC_CID_PROBE) m->attrib |= 0x0040u;  /* ACK after execution */
    m->seq = link->seq++;
    m->len = plen;
    if (plen) memcpy(m->data, payload, plen);
    bool probe = cmd_id == RC_CID_PROBE;
    if (api.send(link->client, m, probe ? 1000000 : 100000, resp, &rl) != 0) return false;
    if (!probe) return true;
    const duss_msg_t *reply = (const duss_msg_t *)resp;
#ifdef RC_N3_CUSTOM
    if (rl != sizeof RC_PROBE_REPLY - 1 || reply->len != rl ||
        memcmp(reply->data, RC_PROBE_REPLY, rl)) return false;
#endif
    size_t pfx = sizeof RC_PROBE_PREFIX - 1;
    if (reply->len >= pfx + 1 && reply->len < sizeof link->version &&
        memcmp(reply->data, RC_PROBE_PREFIX, pfx) == 0) {
        memcpy(link->version, reply->data, reply->len);
        link->version[reply->len] = '\0';
        return true;
    }
    return false;
}

bool rc_nrf_link_probe(rc_nrf_link *link) {
    return send_cmd(link, RC_CID_PROBE, NULL, 0);
}

bool rc_nrf_link_send(rc_nrf_link *link, const uint8_t payload[13]) {
    return send_cmd(link, RC_CID_STICK, payload, 13);
}

bool rc_nrf_link_keepalive(rc_nrf_link *link) {
    return send_cmd(link, RC_CID_KEEPALIVE, NULL, 0);
}

bool rc_nrf_link_signal(rc_nrf_link *link, uint8_t rssi_abs, uint8_t quality) {
    uint8_t pl[2] = {rssi_abs, quality};
    return send_cmd(link, RC_CID_SIGNAL, pl, sizeof pl);
}

void rc_nrf_link_close(rc_nrf_link *link) {
    /* The duss client lives for the process; just mark closed. */
    link->ready = false;
    link->client = NULL;
}

static rc_nrf_probe_status probe_isolated_once(char *ver_out, size_t ver_sz) {
    if (ver_out && ver_sz) ver_out[0] = '\0';
    char self[256];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0 || n >= (ssize_t)sizeof self - 1) return RC_PROBE_NONE;
    self[n] = '\0';
    char *slash = strrchr(self, '/');
    if (!slash) return RC_PROBE_NONE;
    *slash = '\0';
    char flash[288];
    if ((size_t)snprintf(flash, sizeof flash, "%s/rc_flash", self) >= sizeof flash) return RC_PROBE_NONE;
    if (access(flash, X_OK) != 0) return RC_PROBE_NONE;
    int out[2];
    if (pipe(out) < 0) return RC_PROBE_NONE;
    pid_t pid = fork();
    if (pid < 0) { close(out[0]); close(out[1]); return RC_PROBE_NONE; }
    if (pid == 0) {
        close(out[0]);
        if (dup2(out[1], STDOUT_FILENO) < 0) _exit(127);
        if (out[1] > STDERR_FILENO) close(out[1]);
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, STDERR_FILENO);
            if (nul > STDERR_FILENO) close(nul);
        }
        char *const argv[] = { flash, "--probe", NULL };
        execv(flash, argv);
        _exit(127);
    }
    close(out[1]);
    char found_ver[24] = {0};
    rc_nrf_probe_status found = RC_PROBE_NONE;
    FILE *stream = fdopen(out[0], "r");
    if (stream) {
        char line[256];
        while (fgets(line, sizeof line, stream)) {
            line[strcspn(line, "\r\n")] = '\0';
            bool stock = strncmp(line, "Stock ", 6) == 0;
            if (!stock && strncmp(line, RC_PROBE_PREFIX, sizeof RC_PROBE_PREFIX - 1)) continue;
            const char *version = stock ? line + 6 : line;
            size_t len = strlen(version);
            if (!len || len >= sizeof found_ver) continue;
            memcpy(found_ver, version, len + 1);
            found = stock ? RC_PROBE_STOCK : RC_PROBE_CUSTOM;
        }
        fclose(stream);
    } else {
        close(out[0]);
    }
    int st;
    pid_t waited;
    do { waited = waitpid(pid, &st, 0); } while (waited < 0 && errno == EINTR);
    if (waited != pid || !WIFEXITED(st)) return RC_PROBE_NONE;
    int code = WEXITSTATUS(st);
    if (code == RC_DIAG_BUSY) return RC_PROBE_BUSY;
    if (code == RC_DIAG_ERROR) return RC_PROBE_DIAG_ERROR;
    if ((found == RC_PROBE_CUSTOM && code != 0) ||
        (found == RC_PROBE_STOCK && code != 2)) return RC_PROBE_NONE;
#ifdef RC_N3_CUSTOM
    if ((found == RC_PROBE_CUSTOM && strcmp(found_ver, RC_PROBE_REPLY)) ||
        (found == RC_PROBE_STOCK && strcmp(found_ver, N3_TARGET))) return RC_PROBE_NONE;
#endif
    if (ver_out && ver_sz && found != RC_PROBE_NONE)
        snprintf(ver_out, ver_sz, "%s", found_ver);
    return found;
}

rc_nrf_probe_status rc_nrf_probe_isolated(char *ver_out, size_t ver_sz) {
    rc_nrf_probe_status st = probe_isolated_once(ver_out, ver_sz);
    if (st == RC_PROBE_NONE) {
        usleep(250000);
        st = probe_isolated_once(ver_out, ver_sz);
    }
    return st;
}

#ifdef RC_N3_CUSTOM
int rc_n3_transfer(bool restore) {
    if (!n3_device()) return -1;
#else
int rc_nrf_install_firmware(const char *image_path, const char *md5hex) {
#endif
    /* Runs in the rc_bridge UI process, installed at <files>/bin/rc_bridge.
     * The flasher is the sibling bin <files>/bin/rc_flash and our shipped image
     * is <files>/assets/nrf_fw.bin(.md5); resolve both from /proc/self/exe so no
     * SDK path handle is needed. Re-install just overwrites, so updating the
     * firmware is the same action; DJI's own update restores the stock image. */
    char self[256];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0 || n >= (ssize_t)sizeof self - 1) return -1;
    self[n] = '\0';
    char *slash = strrchr(self, '/');
    if (!slash) return -1;
    *slash = '\0';                               /* self = <files>/bin */
    char flash[288];
    if ((size_t)snprintf(flash, sizeof flash, "%s/rc_flash", self) >= sizeof flash) return -1;

#ifdef RC_N3_CUSTOM
    char *const argv[] = { flash, restore ? "--restore" : "--install", NULL };
#else
    char imgbuf[320], md5buf[48];
    if (!image_path) {
        char *bin = strrchr(self, '/');
        if (!bin) return -1;
        *bin = '\0';                             /* self = <files> */
        if ((size_t)snprintf(imgbuf, sizeof imgbuf, "%s/assets/nrf_fw.bin", self) >= sizeof imgbuf)
            return -1;
        image_path = imgbuf;
    }
    if (!md5hex) {
        char md5path[336];
        if ((size_t)snprintf(md5path, sizeof md5path, "%s.md5", image_path) >= sizeof md5path)
            return -1;
        int fd = open(md5path, O_RDONLY);
        if (fd < 0) { tgc_log('E', "rc_bridge", "nrf_link: no md5 at %s", md5path); return -1; }
        ssize_t k = read(fd, md5buf, sizeof md5buf - 1);
        close(fd);
        if (k < 32) return -1;
        md5buf[32] = '\0';                        /* 32 hex chars, no newline */
        md5hex = md5buf;
    }

    if (access(flash, X_OK) != 0) { tgc_log('E', "rc_bridge", "nrf_link: %s missing", flash); return -1; }
    if (access(image_path, R_OK) != 0) { tgc_log('E', "rc_bridge", "nrf_link: %s missing", image_path); return -1; }

    tgc_log('I', "rc_bridge", "nrf_link: flashing %s (md5 %.8s)", image_path, md5hex);
    char *const argv[] = { flash, (char *)image_path, (char *)md5hex, NULL };
#endif
    int logs[2];
    if (pipe(logs) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(logs[0]); close(logs[1]); return -1; }
    if (pid == 0) {
        close(logs[0]);
        if (dup2(logs[1], STDOUT_FILENO) < 0 || dup2(logs[1], STDERR_FILENO) < 0) _exit(127);
        if (logs[1] > STDERR_FILENO) close(logs[1]);
        execv(flash, argv);
        _exit(127);
    }
    close(logs[1]);
    FILE *stream = fdopen(logs[0], "r");
    if (stream) {
        char line[256];
        while (fgets(line, sizeof line, stream)) {
            line[strcspn(line, "\r\n")] = 0;
            tgc_log('I', "rc_bridge", "rc_flash: %s", line);
        }
        fclose(stream);
    } else close(logs[0]);
    int st;
    pid_t waited;
    do { waited = waitpid(pid, &st, 0); } while (waited < 0 && errno == EINTR);
    if (waited != pid) return -1;
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    if (code == RC_DIAG_BUSY || code == RC_DIAG_ERROR) return code;
#ifdef RC_N3_CUSTOM
    if (code == 2) return 2;
#endif
    int ok = code == 0;
    tgc_log(ok ? 'I' : 'E', "rc_bridge", "nrf_link: transfer %s (exit %d)",
            ok ? "accepted, verification pending" : "FAILED", code);
    return ok ? 0 : -1;
}
