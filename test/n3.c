/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host only. Exercise the N3 UI with a fake transport and buttons. */
#ifndef TG_HOST
#error "Run on the host with a temporary TG_ROOT"
#endif
#include <assert.h>
#include <unistd.h>
#include "../n3/version.h"
static int init_error;
#define init_duss() (init_error)
#define usleep(n) ((void)0)
#define main n3_main
#include "../n3/restore.c"
#undef main
#undef usleep
#undef init_duss

/* 31 bytes returned by this N3 over USB DUML 00/01. */
static uint8_t version_reply[31] = {
    0, 0, 'z','v','3','0','0',' ','g','f','s','k',' ','v','0','0',
    0,0,0,0,0,0, 0x2f,7,0,0x30, 0,0,0,0,0
};
static unsigned probes, requests, blocks, offset, complete, dialogs;
static bool truncated, silent, drop_ack;
static unsigned payload_size = sizeof version_reply;
static char last_detail[128];
static int consent;
static uint8_t raw[87512];
static char cache[TGC_PATH_MAX], marker[TGC_PATH_MAX];

static int mock_send(void *client, duss_msg_t *m, uint32_t timeout, void *out, uint32_t *len) {
    (void)timeout;
    assert(!client && m->dst_host == 0x0e03);
    duss_msg_t *r = out;
    r->len = 1;
    if (m->msg_id == 1) {
        ++probes;
        assert(!m->len);
        if (silent) return -1;
        memcpy(r->data, version_reply, sizeof version_reply);
        r->len = payload_size;
        /* N3 duss_event_send_sync_v2 returns payload bytes only. */
        *len = r->len - truncated;
        return 0;
    }
    assert(consent == 2 && tgc_exists(marker));
    switch (m->msg_id) {
    case 7:
        ++requests;
        offset = blocks = 0;
        break;
    case 12:
        r->len = 6;
        r->data[2] = 1;
        break;
    case 8: {
        uint32_t declared;
        memcpy(&declared, m->data + 1, 4);
        assert(declared == sizeof raw);
        r->len = 3;
        r->data[1] = 108;
        break;
    }
    case 9: {
        uint16_t size;
        uint32_t seq;
        memcpy(&seq, m->data + 1, 4);
        memcpy(&size, m->data + 5, 2);
        assert(seq == blocks++ && size == (seq == 810 ? 32 : 108));
        assert(m->len == 7u + size && offset + size <= sizeof raw);
        assert(!memcmp(raw + offset, m->data + 7, size));
        offset += size;
        break;
    }
    case 10:
        assert(offset == sizeof raw && blocks == 811 && m->len == 17);
        assert(!memcmp(m->data + 1, "\x9e\x2d\x37\x33\xe0\x19\x57\xb4\x8d\xe0\x02\x30\x76\xf7\xd6\x9e",16));
        if (drop_ack) return -1;
        ++complete;
        break;
    default:
        assert(0);
    }
    *len = r->len;
    return 0;
}

void tg_ui_message(tg_ui *ui, const char *title, const char *text) {}
int tg_ui_present(tg_ui *ui) { return 0; }
int tg_ui_detail(tg_ui *ui, const char *title, const char *text, int level) {
    snprintf(last_detail, sizeof last_detail, "%s", text);
    return 0;
}
int tg_ui_dialog(tg_ui *ui, const char *title, const char *text,
                 const char *ok, const char *alt, int danger) {
    ++dialogs;
    assert(danger && *alt);
    if (!strcmp(ok, "Back up")) return consent >= 1;
    assert(!strcmp(ok, "Restore") && tgc_exists(cache));
    return consent == 2;
}

int main(int argc, char **argv) {
    assert(getenv("TG_ROOT") && getenv("TG_ROOT")[0]);
    api.send = mock_send;
    char version[24], boot[TGC_PATH_MAX], dir[TGC_PATH_MAX], expected[24];
    tgc_join(cache, sizeof cache, TG_PATH_DATA, "rc_bridge/stock_1403_zv300.fw.sig");
    tgc_join(marker, sizeof marker, TG_PATH_DATA, "rc_bridge/firmware.pending");
    assert(!setenv("RC_TEST_DEVICE_PROP", "e3t_zv902", 1));
    char detail[128];
    assert(!n3_version(version, detail) && !probes);
    assert(!setenv("RC_TEST_DEVICE_PROP", "e3t_zv300", 1));
    assert(n3_version(version, detail) && !strcmp(version, N3_TARGET));
    init_error = -1001;
    assert(run_restore(NULL) == 1 && probes == 1);
    init_error = 0;
    silent = true;
    assert(run_restore(NULL) == 1 && strstr(last_detail, "code -1"));
    silent = false;
    truncated = true;
    assert(run_restore(NULL) == 1 && strstr(last_detail, "Received 30 bytes"));
    truncated = false;
    payload_size = 1;
    version_reply[0] = 0xe0;
    assert(run_restore(NULL) == 1 && strstr(last_detail, "status 0xe0"));
    version_reply[0] = 0;
    assert(run_restore(NULL) == 1 && strstr(last_detail, "Short radio reply"));
    payload_size = sizeof version_reply;
    memset(version_reply + 22, 0, 4);
    assert(run_restore(NULL) == 1 && strstr(last_detail, "zero application"));
    memcpy(version_reply + 22, "\x2f\x07\x00\x30", 4);
    version_reply[4] = '9';
    assert(run_restore(NULL) == 1 && strstr(last_detail, "Unexpected radio ID"));
    version_reply[4] = '3';
    version_reply[22]--;
    assert(run_restore(NULL) == 1 && strstr(last_detail, "48.00.07.46"));
    version_reply[22]++;
    assert(!requests && !dialogs && !tgc_exists(cache));
    if (argc == 1) {
        assert(run_restore(NULL) == 1 && !dialogs && !requests);
        puts("N3 version, hardware and missing backup guards OK");
        return 0;
    }
    assert(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    assert(f && fread(raw, 1, sizeof raw, f) == sizeof raw && fgetc(f) == EOF);
    fclose(f);
    assert(!run_restore(NULL) && dialogs == 1 && !tgc_exists(cache));
    consent = 1;
    assert(!run_restore(NULL) && dialogs == 3 && tgc_exists(cache) && !requests);
    consent = 2;
    assert(run_restore(NULL) == 1 && !requests); /* Missing boot ID. */
    tgc_path(boot, sizeof boot, "/proc/sys/kernel/random/boot_id");
    tgc_path(dir, sizeof dir, "/proc/sys/kernel/random");
    assert(!tgc_mkdirs(dir, 0700) && !tgc_write_str(boot, "first\n"));
    f = fopen(cache, "r+b");
    assert(f && !fseek(f, 500, SEEK_SET));
    int value = fgetc(f);
    assert(value != EOF && !fseek(f, 500, SEEK_SET));
    fputc(value ^ 1, f);
    fclose(f);
    assert(restore_stock() == RC_TRANSFER_FAILED && !requests);
    assert(!run_restore(NULL) && requests == 1 && complete == 1);
    assert(rc_fw_verify(RC_PROBE_STOCK, N3_TARGET, expected) == RC_VERIFY_REBOOT);
    assert(restore_stock() == RC_TRANSFER_FAILED && requests == 1);
    assert(!tgc_write_str(boot, "second\n"));
    assert(rc_fw_verify(RC_PROBE_NONE, NULL, expected) == RC_VERIFY_NO_REPLY);
    assert(rc_fw_verify(RC_PROBE_STOCK, "48.00.07.45", expected) == RC_VERIFY_MISMATCH);
    assert(!run_restore(NULL) && requests == 1 && !tgc_exists(marker));
    drop_ack = true;
    assert(run_restore(NULL) == 1 && requests == 2 && complete == 1);
    assert(!tgc_write_str(boot, "third\n"));
    assert(run_restore(NULL) == 1 && requests == 2 && tgc_exists(marker));
    puts("N3 mock OK: consent, cache integrity, 811 blocks, MD5, reboot and lost final ACK");
}
