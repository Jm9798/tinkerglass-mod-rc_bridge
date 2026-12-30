/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "stock_fw.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* Build a synthetic IM*H v2 1403/GFSK signed package matching G3/N3 layout. */
static uint8_t *make_pkg(uint32_t raw_size, uint32_t pad, uint32_t sp, uint32_t reset,
                         uint8_t v0, uint8_t v1, uint8_t v2, uint8_t v3, size_t *out_sz) {
    uint32_t hdr_len = 0xe0u, sig_len = 0x180u, payload_off = hdr_len + sig_len;
    uint32_t padded_len = raw_size + pad;
    size_t total = payload_off + padded_len;
    uint8_t *buf = calloc(1, total);
    assert(buf);

    memcpy(buf + 0x00, "IM*H", 4);
    put_le32(buf + 0x04, 2u);
    put_le32(buf + 0x08, (uint32_t)total);
    put_le32(buf + 0x10, hdr_len);
    put_le32(buf + 0x14, sig_len);
    put_le32(buf + 0x18, padded_len);
    put_le32(buf + 0x1c, (uint32_t)total);
    put_le32(buf + 0x20, 0u); /* unencrypted */
    memcpy(buf + 0x28, "PRAK", 4);
    memcpy(buf + 0x40, "1403", 5);
    memcpy(buf + 0x60, "GFSK", 4);
    buf[0x64] = v3;
    buf[0x65] = v2;
    buf[0x66] = v1;
    buf[0x67] = v0;
    memcpy(buf + 0xc0, "1403", 5);
    put_le32(buf + 0xc8, raw_size);

    uint8_t *payload = buf + payload_off;
    put_le32(payload + 0, sp);
    put_le32(payload + 4, reset);
    for (uint32_t i = 8; i < raw_size; ++i)
        payload[i] = (uint8_t)((i * 37u + v3) & 0xffu);

    tgc_sha256 sha;
    tgc_sha256_init(&sha);
    tgc_sha256_update(&sha, payload, padded_len);
    tgc_sha256_final(&sha, buf + 0xa0);

    *out_sz = total;
    return buf;
}

static void test_md5(void) {
    char hex[33];
    rc_stock_fw_md5_hex((const uint8_t *)"", 0, hex);
    assert(strcmp(hex, "d41d8cd98f00b204e9800998ecf8427e") == 0);
    rc_stock_fw_md5_hex((const uint8_t *)"abc", 3, hex);
    assert(strcmp(hex, "900150983cd24fb0d6963f7d28e17f72") == 0);
    const char *msg = "message digest";
    rc_stock_fw_md5_hex((const uint8_t *)msg, strlen(msg), hex);
    assert(strcmp(hex, "f96b697d7cb7938d525a2f31aaf161d0") == 0);
}

static void test_imah_parsing_and_rejection(void) {
    size_t g3_sz = 0, n3_sz = 0;
    uint8_t *g3 = make_pkg(67652u, 28u, 0x20005678u, 0x1215u, 48, 0, 0, 84, &g3_sz);
    uint8_t *n3 = make_pkg(87512u, 8u, 0x20006000u, 0x1301u, 48, 0, 7, 47, &n3_sz);
    assert(g3_sz == 68288u && n3_sz == 88128u);

    /* Structural IM*H v2 parsing accepts valid G3/N3 container layouts. */
    rc_stock_fw_info info;
    assert(rc_stock_fw_parse_imah(g3, g3_sz, &info));
    assert(strcmp(info.version, "48.00.00.84") == 0);
    assert(info.raw_size == 67652u && info.payload_off == 0x260u);
    assert(strlen(info.raw_md5) == 32);

    assert(rc_stock_fw_parse_imah(n3, n3_sz, &info));
    assert(strcmp(info.version, "48.00.07.47") == 0);
    assert(info.raw_size == 87512u && info.payload_off == 0x260u);

    /* CRITICAL SAFETY: synthetic/unknown payloads MUST fail full validation
     * even if size, version, IM*H header, SHA-256, and vector table all pass! */
    assert(!rc_stock_fw_validate(g3, g3_sz, "zv902", NULL));
    assert(!rc_stock_fw_validate(n3, n3_sz, "zv300", NULL));

    /* Allowlist matches ONLY the exact verified G3 48.00.00.84 raw .bin MD5. */
    rc_stock_fw_info allow = {
        .version = "48.00.00.84",
        .raw_size = 67652u,
        .raw_md5 = "2c227b4b35c0cbba261ce7ea2de0afd1",
    };
    assert(rc_stock_fw_is_allowlisted("zv902", &allow));
    assert(!rc_stock_fw_is_allowlisted("zv300", &allow)); /* wrong platform */
    allow.raw_md5[0] = '3';
    assert(!rc_stock_fw_is_allowlisted("zv902", &allow)); /* wrong MD5 */
    allow.raw_md5[0] = '2';
    allow.raw_size = 67680u;
    assert(!rc_stock_fw_is_allowlisted("zv902", &allow)); /* padded size rejected */
    allow.raw_size = 67652u;
    strcpy(allow.version, "48.00.00.85");
    assert(!rc_stock_fw_is_allowlisted("zv902", &allow)); /* unverified version */

    /* Reject bad magic. */
    g3[3] = 'X';
    assert(!rc_stock_fw_parse_imah(g3, g3_sz, NULL));
    g3[3] = 'H';

    /* Reject encrypted package. */
    put_le32(g3 + 0x20, 1u);
    assert(!rc_stock_fw_parse_imah(g3, g3_sz, NULL));
    put_le32(g3 + 0x20, 0u);

    /* Reject wrong module ID. */
    g3[0x43] = '5';
    assert(!rc_stock_fw_parse_imah(g3, g3_sz, NULL));
    g3[0x43] = '3';

    /* Reject single-byte payload corruption (SHA-256 mismatch). */
    g3[0x260 + 100] ^= 0x01u;
    assert(!rc_stock_fw_parse_imah(g3, g3_sz, NULL));
    g3[0x260 + 100] ^= 0x01u;

    /* Reject non-zero trailing padding even with updated SHA-256. */
    g3[0x260 + 67652u] = 0xaa;
    tgc_sha256 sha;
    tgc_sha256_init(&sha);
    tgc_sha256_update(&sha, g3 + 0x260, 67680u);
    tgc_sha256_final(&sha, g3 + 0xa0);
    assert(!rc_stock_fw_parse_imah(g3, g3_sz, NULL));

    /* Reject invalid Cortex-M reset vector (even address) and out-of-range SP. */
    size_t bad_sz = 0;
    uint8_t *bad_vec = make_pkg(1024u, 0u, 0x20005678u, 0x1200u, 48, 0, 0, 1, &bad_sz);
    assert(!rc_stock_fw_parse_imah(bad_vec, bad_sz, NULL));
    free(bad_vec);

    uint8_t *bad_sp = make_pkg(1024u, 0u, 0x10000000u, 0x1201u, 48, 0, 0, 1, &bad_sz);
    assert(!rc_stock_fw_parse_imah(bad_sp, bad_sz, NULL));
    free(bad_sp);

    /* Reject unaligned raw_size. */
    uint8_t *bad_align = make_pkg(1022u, 2u, 0x20005678u, 0x1201u, 48, 0, 0, 1, &bad_sz);
    assert(!rc_stock_fw_parse_imah(bad_align, bad_sz, NULL));
    free(bad_align);

    free(g3);
    free(n3);
}

static void test_unverified_and_n3_blocked(void) {
    assert(getenv("TG_ROOT"));
    char part_a[TGC_PATH_MAX], part_b[TGC_PATH_MAX], backup[TGC_PATH_MAX];
    tgc_path(part_a, sizeof part_a, "/blackbox/upgrade/part_a");
    tgc_path(part_b, sizeof part_b, "/blackbox/upgrade/part_b");
    tgc_path(backup, sizeof backup, "/blackbox/upgrade/backup");
    assert(tgc_mkdirs(part_a, 0755) == 0);
    assert(tgc_mkdirs(part_b, 0755) == 0);

    size_t g3_sz = 0, n3_sz = 0;
    uint8_t *fake_g3 = make_pkg(67652u, 28u, 0x20005678u, 0x1215u, 48, 0, 0, 84, &g3_sz);
    uint8_t *fake_n3 = make_pkg(87512u, 8u, 0x20006000u, 0x1301u, 48, 0, 7, 47, &n3_sz);

    char g3_file[TGC_PATH_MAX], n3_file[TGC_PATH_MAX];
    snprintf(g3_file, sizeof g3_file, "%s/zv902_1403_v48.00.00.84_20260114.pro.fw.sig", part_a);
    snprintf(n3_file, sizeof n3_file, "%s/zv300_1403_v48.00.07.47_20260114.pro.fw.sig", part_b);
    assert(tgc_write_atomic(g3_file, fake_g3, g3_sz, 0600) == 0);
    assert(tgc_write_atomic(n3_file, fake_n3, n3_sz, 0600) == 0);
    assert(symlink(part_a, backup) == 0);

    /* Unverified/mismatched-MD5 G3 package must be rejected and NOT cached. */
    assert(setenv("RC_STOCK_PLATFORM", "zv902", 1) == 0);
    rc_stock_fw_info info;
    assert(!rc_stock_fw_find(&info, true));

    /* Extracting an unverified package directly must also fail. */
    memset(&info, 0, sizeof info);
    snprintf(info.source_path, sizeof info.source_path, "%s", g3_file);
    snprintf(info.platform, sizeof info.platform, "zv902");
    char raw_path[TGC_PATH_MAX], md5[33];
    assert(!rc_stock_fw_extract(&info, raw_path, sizeof raw_path, md5));

    /* N3 is intentionally not allowlisted yet and must be blocked, even if a
     * caller passes a spoofed info.platform="zv902" into rc_stock_fw_extract. */
    assert(setenv("RC_STOCK_PLATFORM", "zv300", 1) == 0);
    assert(!rc_stock_fw_find(&info, true));
    memset(&info, 0, sizeof info);
    snprintf(info.source_path, sizeof info.source_path, "%s", g3_file);
    snprintf(info.platform, sizeof info.platform, "zv902");
    assert(!rc_stock_fw_extract(&info, raw_path, sizeof raw_path, md5));

    free(fake_g3);
    free(fake_n3);
}

int main(void) {
    test_md5();
    test_imah_parsing_and_rejection();
    test_unverified_and_n3_blocked();
    puts("Stock 1403 IM*H validation, strict MD5 allowlist, and N3 block OK");
    return 0;
}
