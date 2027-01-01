// SPDX-License-Identifier: AGPL-3.0-or-later
/* N3 only. Both transfer directions use fixed, verified in-memory bytes.
 * No filename, image digest or target can be supplied on the command line. */
#ifndef RC_N3_CUSTOM
#error "Build through n3/build.sh --custom"
#endif
#include "version.h"
#include "../firmware/flasher/flash_client.h"
#include "../firmware/flasher/radio_transfer.h"
#include "stock_fw.h"
#include "fw_verify.h"
#include "n3_image.h"

enum radio_state { NO_MATCH, STOCK, CUSTOM, MANAGEMENT_ONLY };

static enum radio_state identify_radio(void) {
    if (!n3_device()) return NO_MATCH;
    uint8_t buf[HDR] = {0}, resp[HDR + 64] = {0};
    uint32_t received = sizeof resp;
    duss_msg_t *m = (duss_msg_t *)buf, *r = (duss_msg_t *)resp;
    m->msg_id = RC_DUSS_ID(RC_CMD_SET, RC_CID_PROBE);
    m->dst_host = 0x0600;
    m->attrib = NEED_ACK | SEQ_ATTR;
    m->seq = g_seq++;
    if (!api.send(g_cl, m, 1000000, resp, &received) &&
        valid_reply(r, received, sizeof resp) &&
        r->len >= sizeof RC_PROBE_PREFIX - 1 &&
        !memcmp(r->data, RC_PROBE_PREFIX, sizeof RC_PROBE_PREFIX - 1)) {
        if (r->len == sizeof RC_PROBE_REPLY - 1 &&
            !memcmp(r->data, RC_PROBE_REPLY, r->len)) {
            tgc_log('I', "rc_bridge", "N3 private probe confirmed " RC_PROBE_REPLY);
            return CUSTOM;
        }
        tgc_log('W', "rc_bridge", "Different RC Bridge firmware detected.");
        return NO_MATCH;
    }

    char version[24], detail[128];
    bool known = n3_version(version, detail);
    tgc_log(known ? 'I' : 'W', "rc_bridge", "N3 get_version. %s", detail);
    if (!known) return NO_MATCH;
    if (!strcmp(version, N3_TARGET)) return STOCK;
    /* A failed private route must never authorize the relay. The stock
     * command 7 path may still recover this specific pending N3 image. */
    char management[24];
    snprintf(management, sizeof management, "%02u.%02u.%02u.%02u",
             RC_VER_B3, RC_VER_B2, RC_VER_B1, RC_VER_B0);
    return !strcmp(version, management) ? MANAGEMENT_ONLY : NO_MATCH;
}

struct transfer_image {
    const uint8_t *bytes;
    uint32_t size;
    uint8_t digest[16];
    bool private_dfu;
};

static rc_verification send_image(void *context) {
    const struct transfer_image *image = context;
    if (image->private_dfu) request_custom_dfu();
    return transfer(image->bytes, image->size, image->digest) == 0
        ? RC_VERIFY_REBOOT : RC_VERIFY_INCOMPLETE;
}

static bool custom_image_valid(void) {
    tgc_sha256 sha;
    uint8_t digest[32];
    tgc_sha256_init(&sha);
    tgc_sha256_update(&sha, n3_image, sizeof n3_image);
    tgc_sha256_final(&sha, digest);
    return !memcmp(digest, n3_image_sha256, sizeof digest);
}

static rc_verification change_radio(bool restore) {
    static uint8_t pkg[RC_STOCK_MAX_PKG];
    rc_stock_fw_info backup;
    if (!n3_device() || !rc_stock_fw_read_n3_cache(pkg, &backup) ||
        strcmp(backup.version, N3_TARGET)) {
        fprintf(stderr, "Missing or invalid N3 stock backup.\n");
        return RC_TRANSFER_FAILED;
    }

    char expected[24];
    rc_verification prior = rc_fw_verify(RC_PROBE_NONE, NULL, expected);
    bool pending_custom = prior == RC_VERIFY_NO_REPLY && !strcmp(expected, RC_PROBE_REPLY);
    if (prior != RC_VERIFY_NONE && !(restore && pending_custom)) {
        fprintf(stderr, "An earlier transfer is unresolved. Check after a full reboot.\n");
        return RC_TRANSFER_FAILED;
    }
    struct transfer_image image = {0};
    char md5[33];
    if (restore) {
        image.bytes = pkg + backup.payload_off;
        image.size = backup.raw_size;
        memcpy(md5, backup.raw_md5, sizeof md5);
    } else {
        if (!custom_image_valid()) return RC_TRANSFER_FAILED;
        image.bytes = n3_image;
        image.size = sizeof n3_image;
        rc_stock_fw_md5_hex(image.bytes, image.size, md5);
    }
    for (unsigned i = 0; i < sizeof image.digest; ++i)
        if (sscanf(md5 + 2*i, "%2hhx", &image.digest[i]) != 1)
            return RC_TRANSFER_FAILED;

    /* Fresh probe in this process immediately before the transfer. No
     * update-in-place, generic DFU or fallback to an unidentified radio. */
    enum radio_state state = identify_radio();
    if (restore ? !(state == CUSTOM || (pending_custom && state == MANAGEMENT_ONLY))
                : state != STOCK) {
        fprintf(stderr, "No matching live N3 %s radio.\n", restore ? "custom" : "stock");
        return RC_TRANSFER_FAILED;
    }
    image.private_dfu = state == CUSTOM;
    return rc_fw_record_transfer(restore ? N3_TARGET : RC_PROBE_REPLY, restore,
                                 send_image, &image);
}

int main(int argc, char **argv) {
    if (argc != 2 || !n3_device()) return 1;
    bool probe = !strcmp(argv[1], "--probe");
    bool restore = !strcmp(argv[1], "--restore");
    if (!probe && !restore && strcmp(argv[1], "--install")) return 1;
    int status = open_diag();
    if (status) return status;
    if (probe) {
        switch (identify_radio()) {
        case CUSTOM: puts(RC_PROBE_REPLY); return 0;
        case STOCK: puts("Stock " N3_TARGET); return 2;
        default: return 1;
        }
    }
    rc_verification result = change_radio(restore);
    if (result == RC_VERIFY_REBOOT) return 0;
    return result == RC_VERIFY_INCOMPLETE ? 2 : 1;
}
