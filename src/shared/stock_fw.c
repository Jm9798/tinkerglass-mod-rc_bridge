/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "stock_fw.h"
#include "platform_guard.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *platform;
    const char *version;
    uint32_t raw_size;
    const char *raw_md5;
} rc_stock_allow_entry;

/*
 * Hardware-verified stock nRF52810 raw binary allowlist.
 *
 * We intentionally refuse to flash any extracted image whose platform, version,
 * exact raw .bin size, and MD5 are not explicitly listed here.
 *
 * Backup-only packages are checked separately and never added here.
 */
static const rc_stock_allow_entry k_allowlist[] = {
    /* DJI Goggles 3 (zv902) firmware 01.00.1600 -> stock radio 48.00.00.84 */
    { "zv902", "48.00.00.84", 67652u, "2c227b4b35c0cbba261ce7ea2de0afd1" },
};

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rotl32(uint32_t x, unsigned n) {
    return (x << n) | (x >> (32u - n));
}

/* ---- RFC 1321 MD5 (self-contained, no external subprocess) ------------------ */

static void md5_transform(uint32_t state[4], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
        0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
        0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
        0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
    };
    static const uint8_t s[64] = {
        7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,
        5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,
        4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,
        6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,
    };
    uint32_t m[16];
    for (unsigned i = 0; i < 16; ++i) m[i] = le32(block + 4u * i);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (unsigned i = 0; i < 64; ++i) {
        uint32_t f, g;
        if (i < 16)      { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5u * i + 1u) & 15u; }
        else if (i < 48) { f = b ^ c ^ d;          g = (3u * i + 5u) & 15u; }
        else             { f = c ^ (b | ~d);       g = (7u * i) & 15u; }
        uint32_t tmp = d;
        d = c;
        c = b;
        b += rotl32(a + f + k[i] + m[g], s[i]);
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

void rc_stock_fw_md5_hex(const uint8_t *data, size_t len, char out[33]) {
    uint32_t state[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    size_t off = 0;
    while (off + 64 <= len) {
        md5_transform(state, data + off);
        off += 64;
    }
    uint8_t tail[128];
    memset(tail, 0, sizeof tail);
    size_t rem = len - off;
    if (rem) memcpy(tail, data + off, rem);
    tail[rem] = 0x80u;
    size_t total_tail = rem < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8u;
    for (unsigned i = 0; i < 8; ++i)
        tail[total_tail - 8 + i] = (uint8_t)(bits >> (8u * i));
    md5_transform(state, tail);
    if (total_tail == 128) md5_transform(state, tail + 64);

    static const char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned j = 0; j < 4; ++j) {
            uint8_t byte = (uint8_t)(state[i] >> (8u * j));
            out[8u * i + 2u * j]     = hex[byte >> 4];
            out[8u * i + 2u * j + 1] = hex[byte & 0xfu];
        }
    }
    out[32] = '\0';
}

/* ---- Platform helpers ------------------------------------------------------- */

static bool current_platform(char *out, size_t n) {
    if (!out || n == 0) return false;
    out[0] = '\0';
#ifdef TG_HOST
    const char *env = getenv("RC_STOCK_PLATFORM");
    if (env && env[0]) {
        snprintf(out, n, "%s", env);
        return true;
    }
#endif
    return rc_detect_device_platform(out, n);
}

static bool platform_has_restore_entry(const char *platform) {
    if (!platform || !platform[0]) return false;
    for (unsigned i = 0; i < sizeof k_allowlist / sizeof k_allowlist[0]; ++i) {
        if (strcasecmp(k_allowlist[i].platform, platform) == 0) return true;
    }
    return false;
}

/* ---- IM*H v2 validation & strict allowlist ---------------------------------- */

static void sha256_bytes(const uint8_t *buf, size_t size, uint8_t digest[32]) {
    tgc_sha256 sha;
    tgc_sha256_init(&sha);
    tgc_sha256_update(&sha, buf, size);
    tgc_sha256_final(&sha, digest);
}

bool rc_stock_fw_parse_imah(const uint8_t *buf, size_t size, rc_stock_fw_info *info) {
    if (!buf || size < 0x260u + RC_STOCK_MIN_RAW || size > RC_STOCK_MAX_PKG) return false;
    if (memcmp(buf, "IM*H", 4) != 0) return false;
    if (le32(buf + 0x04) != 2u) return false;
    if (le32(buf + 0x08) != size) return false;

    uint32_t hdr_len = le32(buf + 0x10);
    uint32_t sig_len = le32(buf + 0x14);
    uint32_t padded_len = le32(buf + 0x18);
    if (hdr_len < 0xe0u || hdr_len > 0x400u || sig_len < 0x80u || sig_len > 0x1000u)
        return false;
    uint32_t payload_off = hdr_len + sig_len;
    if (padded_len < RC_STOCK_MIN_RAW || padded_len > RC_STOCK_MAX_RAW ||
        (size_t)payload_off + (size_t)padded_len != size)
        return false;

    /* Must be unencrypted (enc_alg == 0) and identify module 1403 / GFSK. */
    if (le32(buf + 0x20) != 0u) return false;
    if (memcmp(buf + 0x40, "1403", 5) != 0) return false;
    if (memcmp(buf + 0x60, "GFSK", 4) != 0) return false;
    if (memcmp(buf + 0xc0, "1403", 5) != 0) return false;

    /* Verify header SHA-256 (+0xa0) over the full padded payload. */
    uint8_t digest[32];
    sha256_bytes(buf + payload_off, padded_len, digest);
    if (memcmp(digest, buf + 0xa0, 32) != 0) return false;

    /* Exact unpadded app size lives at +0xc8; trailing padding must be zero. */
    uint32_t raw_size = le32(buf + 0xc8);
    if (raw_size <= RC_STOCK_MIN_RAW || raw_size > padded_len ||
        raw_size > RC_STOCK_MAX_RAW || (raw_size & 3u) != 0u)
        return false;
    const uint8_t *payload = buf + payload_off;
    for (uint32_t i = raw_size; i < padded_len; ++i)
        if (payload[i] != 0u) return false;

    /* Cortex-M4 vector table sanity for nRF52810 app at flash 0x1000. */
    uint32_t sp = le32(payload + 0);
    uint32_t reset = le32(payload + 4);
    if (sp < 0x20000000u || sp > 0x20010000u || (sp & 3u) != 0u) return false;
    if ((reset & 1u) == 0u) return false;
    uint32_t reset_addr = reset & ~1u;
    if (reset_addr < 0x10c0u || reset_addr >= 0x1000u + raw_size) return false;

    if (info) {
        snprintf(info->version, sizeof info->version, "%02u.%02u.%02u.%02u",
                 buf[0x67], buf[0x66], buf[0x65], buf[0x64]);
        info->raw_size = raw_size;
        info->payload_off = payload_off;
        rc_stock_fw_md5_hex(payload, raw_size, info->raw_md5);
    }
    return true;
}

bool rc_stock_fw_is_allowlisted(const char *platform, const rc_stock_fw_info *info) {
    if (!platform || !platform[0] || !info) return false;
    for (unsigned i = 0; i < sizeof k_allowlist / sizeof k_allowlist[0]; ++i) {
        const rc_stock_allow_entry *e = &k_allowlist[i];
        if (strcasecmp(e->platform, platform) == 0 &&
            strcmp(e->version, info->version) == 0 &&
            e->raw_size == info->raw_size &&
            strcasecmp(e->raw_md5, info->raw_md5) == 0) {
            return true;
        }
    }
    return false;
}

bool rc_stock_fw_validate(const uint8_t *buf, size_t size, const char *platform,
                          rc_stock_fw_info *info) {
    char detected[48] = {0};
    const char *plat = (platform && platform[0]) ? platform
                       : (current_platform(detected, sizeof detected) ? detected : "");
    rc_stock_fw_info parsed;
    memset(&parsed, 0, sizeof parsed);
    if (!rc_stock_fw_parse_imah(buf, size, &parsed)) return false;
    if (!rc_stock_fw_is_allowlisted(plat, &parsed)) {
        tgc_log('W', "rc_bridge",
                "stock_fw: rejected unverified %s radio v%s (%u B, md5 %.8s)",
                plat ? plat : "?", parsed.version, parsed.raw_size, parsed.raw_md5);
        return false;
    }
    if (info) {
        snprintf(info->version, sizeof info->version, "%s", parsed.version);
        snprintf(info->platform, sizeof info->platform, "%s", plat);
        snprintf(info->raw_md5, sizeof info->raw_md5, "%s", parsed.raw_md5);
        info->raw_size = parsed.raw_size;
        info->payload_off = parsed.payload_off;
    }
    return true;
}

/* N3 01.00.0900 backup. Pin the saved .fw.sig, including the header
 * and signature bytes outside the payload checksum. */
static bool validate_backup(const uint8_t *buf, size_t size, const char *platform,
                            rc_stock_fw_info *info) {
    if (strcmp(platform, "zv300") != 0)
        return rc_stock_fw_validate(buf, size, platform, info);

    static const char package_sha256[] =
        "81091ef1623da8765c3e4f79b26adb0c88d9aac1c341ae9b8ecffe358f754be0";
    rc_stock_fw_info parsed = {0};
    if (size != 88128u || !rc_stock_fw_parse_imah(buf, size, &parsed) ||
        strcmp(parsed.version, "48.00.07.47") != 0 || parsed.raw_size != 87512u ||
        strcmp(parsed.raw_md5, "9e2d3733e01957b48de0023076f7d69e") != 0)
        return false;

    uint8_t digest[32];
    char hex[65];
    sha256_bytes(buf, size, digest);
    for (unsigned i = 0; i < sizeof digest; ++i)
        snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    if (strcmp(hex, package_sha256) != 0) return false;

    snprintf(parsed.platform, sizeof parsed.platform, "%s", platform);
    *info = parsed;
    return true;
}

/* ---- A/B slot scanning, caching & extraction -------------------------------- */

static bool read_file_bounded(const char *path, uint8_t *buf, size_t max_sz, size_t *out_sz) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if (st.st_size < (off_t)(0x260u + RC_STOCK_MIN_RAW) || (size_t)st.st_size > max_sz)
        return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t want = (size_t)st.st_size, got = 0;
    while (got < want) {
        ssize_t n = read(fd, buf + got, want - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); return false; }
        got += (size_t)n;
    }
    uint8_t extra;
    ssize_t tail = read(fd, &extra, 1);
    close(fd);
    if (tail != 0) return false;
    *out_sz = got;
    return true;
}

static bool ends_with_ci(const char *s, const char *suffix) {
    size_t slen = strlen(s), suflen = strlen(suffix);
    return slen >= suflen && strcasecmp(s + slen - suflen, suffix) == 0;
}

static bool matches_platform_1403(const char *name, const char *platform) {
    char prefix[32];
    int plen = snprintf(prefix, sizeof prefix, "%s_1403_", platform);
    if (plen <= 0 || (size_t)plen >= sizeof prefix) return false;
    return strncasecmp(name, prefix, (size_t)plen) == 0 && ends_with_ci(name, ".fw.sig");
}

static bool cache_path_for(const char *platform, char *out, size_t n, bool make_dir) {
    char dir[TGC_PATH_MAX];
    tgc_join(dir, sizeof dir, TG_PATH_DATA, "rc_bridge");
    int len = snprintf(out, n, "%s/stock_1403_%s.fw.sig", dir, platform);
    if (len < 0 || (size_t)len >= n) return false;
    return !make_dir || tgc_mkdirs(dir, 0755) == 0;
}

static bool files_equal(const char *path, const uint8_t *buf, size_t size) {
    uint8_t *existing = malloc(size);
    if (!existing) return false;
    size_t existing_sz = 0;
    bool same = read_file_bounded(path, existing, size, &existing_sz) &&
                existing_sz == size && memcmp(existing, buf, size) == 0;
    free(existing);
    return same;
}

static bool cache_verified_copy(const char *platform, const uint8_t *buf, size_t size) {
    char dst[TGC_PATH_MAX];
    if (!cache_path_for(platform, dst, sizeof dst, true)) return false;
    if (files_equal(dst, buf, size)) return true;
    if (tgc_write_atomic(dst, buf, size, 0644) != 0 || !files_equal(dst, buf, size)) {
        tgc_log('E', "rc_bridge", "stock_fw: could not verify backup at %s", dst);
        return false;
    }
    tgc_log('I', "rc_bridge", "stock_fw: cached verified stock 1403 backup at %s (%zu B)", dst, size);
    return true;
}

static bool scan_upgrade_dir(const char *abs_dir, const char *platform,
                             rc_stock_fw_info *out, bool cache_backup) {
    char dir_path[TGC_PATH_MAX];
    tgc_path(dir_path, sizeof dir_path, abs_dir);
    DIR *dir = opendir(dir_path);
    if (!dir) return false;

    uint8_t *buf = malloc(RC_STOCK_MAX_PKG);
    if (!buf) { closedir(dir); return false; }

    bool found = false;
    rc_stock_fw_info best;
    memset(&best, 0, sizeof best);
    size_t best_sz = 0;
    uint8_t *best_buf = NULL;

    struct dirent *ent;
    while ((ent = readdir(dir))) {
        if (ent->d_name[0] == '.') continue;
        if (!matches_platform_1403(ent->d_name, platform)) continue;
        char full[TGC_PATH_MAX];
        if ((size_t)snprintf(full, sizeof full, "%s/%s", dir_path, ent->d_name) >= sizeof full)
            continue;
        size_t sz = 0;
        rc_stock_fw_info cand;
        memset(&cand, 0, sizeof cand);
        if (!read_file_bounded(full, buf, RC_STOCK_MAX_PKG, &sz)) continue;
        if (!validate_backup(buf, sz, platform, &cand)) continue;
        if (!found || strcmp(cand.version, best.version) > 0) {
            snprintf(cand.source_path, sizeof cand.source_path, "%s", full);
            cand.from_cache = false;
            best = cand;
            if (cache_backup) {
                free(best_buf);
                best_buf = malloc(sz);
                if (best_buf) {
                    memcpy(best_buf, buf, sz);
                    best_sz = sz;
                }
            }
            found = true;
        }
    }

    free(buf);
    closedir(dir);
    if (found) {
        if (best_buf) best.cache_verified = cache_verified_copy(platform, best_buf, best_sz);
        if (out) *out = best;
    }

    free(best_buf);
    return found;
}

bool rc_stock_fw_find(rc_stock_fw_info *out, bool cache_backup) {
    if (out) memset(out, 0, sizeof *out);
    char platform[48] = {0};
    if (!current_platform(platform, sizeof platform) ||
        (strcmp(platform, "zv300") != 0 && !platform_has_restore_entry(platform)))
        return false;

    /* Prefer DJI's active "backup" symlink, then scan both A/B slots directly. */
    static const char *const dirs[] = {
        "/blackbox/upgrade/backup",
        "/blackbox/upgrade/part_a",
        "/blackbox/upgrade/part_b",
    };
    for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; ++i) {
        if (scan_upgrade_dir(dirs[i], platform, out, cache_backup)) return true;
    }

    /* Fall back to our cached backup under TG_PATH_DATA/rc_bridge/. */
    char cache[TGC_PATH_MAX];
    if (!cache_path_for(platform, cache, sizeof cache, false)) return false;
    uint8_t *buf = malloc(RC_STOCK_MAX_PKG);
    if (!buf) return false;
    size_t sz = 0;
    rc_stock_fw_info cand;
    memset(&cand, 0, sizeof cand);
    bool ok = read_file_bounded(cache, buf, RC_STOCK_MAX_PKG, &sz) &&
              validate_backup(buf, sz, platform, &cand);
    free(buf);
    if (!ok) return false;
    snprintf(cand.source_path, sizeof cand.source_path, "%s", cache);
    cand.from_cache = true;
    cand.cache_verified = true;
    if (out) *out = cand;
    return true;
}

bool rc_stock_fw_read_n3_cache(uint8_t pkg[RC_STOCK_MAX_PKG], rc_stock_fw_info *info) {
    char platform[48], path[TGC_PATH_MAX];
    size_t size;
    return pkg && info && rc_detect_device_platform(platform, sizeof platform) &&
           !strcmp(platform, "zv300") && cache_path_for(platform, path, sizeof path, false) &&
           read_file_bounded(path, pkg, RC_STOCK_MAX_PKG, &size) &&
           validate_backup(pkg, size, platform, info);
}

bool rc_stock_fw_extract(const rc_stock_fw_info *info, char *raw_path_out,
                         size_t raw_path_sz, char md5_out[33]) {
    if (!info || !info->source_path[0] || !raw_path_out || raw_path_sz == 0 || !md5_out)
        return false;
    char platform[48] = {0};
    /* Backup recognition alone must never stage an image for rc_flash. */
    if (!current_platform(platform, sizeof platform) || !platform_has_restore_entry(platform))
        return false;
    if (info->platform[0] && strcasecmp(info->platform, platform) != 0) return false;

    uint8_t *buf = malloc(RC_STOCK_MAX_PKG);
    if (!buf) return false;
    size_t sz = 0;
    rc_stock_fw_info verified;
    memset(&verified, 0, sizeof verified);
    bool ok = read_file_bounded(info->source_path, buf, RC_STOCK_MAX_PKG, &sz) &&
              rc_stock_fw_validate(buf, sz, platform, &verified);
    if (!ok) {
        free(buf);
        tgc_log('E', "rc_bridge", "stock_fw: validation/allowlist failed for %s", info->source_path);
        return false;
    }

    char run_dir[TGC_PATH_MAX];
    tgc_join(run_dir, sizeof run_dir, TG_PATH_RUN, "rc_bridge");
    (void)tgc_mkdirs(run_dir, 0755);
    if ((size_t)snprintf(raw_path_out, raw_path_sz, "%s/stock_1403.bin", run_dir) >= raw_path_sz) {
        free(buf);
        return false;
    }

    const uint8_t *raw = buf + verified.payload_off;
    snprintf(md5_out, 33, "%s", verified.raw_md5);
    int wr = tgc_write_atomic(raw_path_out, raw, verified.raw_size, 0600);
    free(buf);
    if (wr != 0) {
        tgc_log('E', "rc_bridge", "stock_fw: could not write %s", raw_path_out);
        return false;
    }
    tgc_log('I', "rc_bridge", "stock_fw: extracted verified %s v%s (%u B, md5 %s)",
            info->source_path, verified.version, verified.raw_size, md5_out);
    return true;
}
