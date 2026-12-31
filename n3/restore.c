// SPDX-License-Identifier: AGPL-3.0-or-later
/* Experimental same-version stock test only. No path, digest or target
 * arguments. The ordinary RC Bridge flasher remains G3-only. */
#include "version.h"
#include "../firmware/flasher/radio_transfer.h"
#include "fw_verify.h"
#include "stock_fw.h"
#include "instance.h"
#include "tg_ui.h"

#define N3_TARGET "48.00.07.47"

static bool query_radio(char version[24], char detail[128]) {
    bool replied = n3_version(version, detail);
    tgc_log(replied ? 'I' : 'E', "rc_bridge", "N3 get_version. %s", detail);
    if (replied && strcmp(version, N3_TARGET))
        snprintf(detail, 128, "Radio reports %s. This build requires " N3_TARGET ".", version);
    return replied;
}

struct stock_image {
    uint8_t pkg[RC_STOCK_MAX_PKG];
    rc_stock_fw_info info;
    uint8_t digest[16];
};

static rc_verification send_stock(void *context) {
    const struct stock_image *image = context;
    const uint8_t *raw = image->pkg + image->info.payload_off;
    if (transfer(raw, image->info.raw_size, image->digest)) {
        tgc_log('E', "rc_bridge", "N3 transfer unconfirmed. Retaining incomplete record.");
        return RC_VERIFY_INCOMPLETE;
    }
    return RC_VERIFY_REBOOT;
}

static rc_verification restore_stock(void) {
    static struct stock_image image;
    char current[24], expected[24], detail[128];
    if (!n3_device() || rc_fw_verify(RC_PROBE_NONE, NULL, expected) != RC_VERIFY_NONE ||
        !rc_stock_fw_read_n3_cache(image.pkg, &image.info) ||
        strcmp(image.info.version, N3_TARGET)) return RC_TRANSFER_FAILED;
    for (unsigned i = 0; i < sizeof image.digest; ++i)
        if (sscanf(image.info.raw_md5 + 2*i, "%2hhx", &image.digest[i]) != 1)
            return RC_TRANSFER_FAILED;

    /* Recheck after the dialog. A different version, loader or no response
     * must never be treated as permission to begin an upgrade. */
    if (!query_radio(current, detail) || strcmp(current, N3_TARGET)) return RC_TRANSFER_FAILED;
    return rc_fw_record_transfer(N3_TARGET, true, send_stock, &image);
}

static int show_result(tg_ui *ui, rc_verification state) {
    const char *msg;
    switch (state) {
    case RC_VERIFY_REBOOT:
        msg = "Transfer accepted. Power off fully, power on and reopen this app to check the radio version.";
        break;
    case RC_VERIFY_CONFIRMED:
        msg = "Radio reports " N3_TARGET " after reboot. This confirms the running version only.";
        break;
    case RC_VERIFY_MISMATCH:
        msg = "Radio version differs after reboot. Restore remains unverified.";
        break;
    case RC_VERIFY_NO_REPLY:
        msg = "No valid N3 radio reply after reboot. Restore remains unverified.";
        break;
    case RC_VERIFY_INCOMPLETE:
        msg = "Incomplete transfer record. Do not retry. Check the log before using the radio.";
        break;
    case RC_VERIFY_UNAVAILABLE:
        msg = "Cannot verify the boot or transfer record. Restore blocked.";
        break;
    default:
        msg = "Radio or backup check failed. No transfer started.";
        break;
    }
    bool ok = state == RC_VERIFY_REBOOT || state == RC_VERIFY_CONFIRMED;
    tg_ui_detail(ui, "N3 stock radio", msg, ok ? 0 : 1);
    return ok ? 0 : 1;
}

static int run_restore(tg_ui *ui) {
    char current[24] = {0}, expected[24], detail[128];
    tg_ui_message(ui, "N3 stock radio", "Checking radio and backup");
    if (tg_ui_present(ui) != 0) return 1;
    bool connected = init_duss() == 0;
    bool replied = connected && query_radio(current, detail);
    if (!connected) tgc_log('E', "rc_bridge", "N3 DUSS initialization failed before get_version.");
    rc_verification state = rc_fw_verify(replied ? RC_PROBE_STOCK : RC_PROBE_NONE,
                                         current, expected);
    if (state != RC_VERIFY_NONE) return show_result(ui, state);
    if (!connected) {
        tg_ui_detail(ui, "N3 restore blocked", "Cannot open the DUSS client. No radio query sent.", 1);
        return 1;
    }
    if (!replied || strcmp(current, N3_TARGET)) {
        tg_ui_detail(ui, "N3 restore blocked", detail, 1);
        return 1;
    }
    rc_stock_fw_info info;
    if (!rc_stock_fw_find(&info, false) ||
        strcmp(info.platform, "zv300") || strcmp(info.version, N3_TARGET)) {
        tg_ui_detail(ui, "N3 restore blocked", "Cannot verify the stock backup on these goggles.", 1);
        return 1;
    }
    tg_ui_message(ui, "N3 stock radio", "Running " N3_TARGET ". Stock package matches.");
    if (tg_ui_present(ui) != 0) return 1;
    if (tg_ui_dialog(ui, "Save stock backup?",
                     "Radio " N3_TARGET " verified. Save a local copy before any restore?",
                     "Back up", "Close", 1) != 1) return 0;
    if (!rc_stock_fw_find(&info, true) || !info.cache_verified ||
        strcmp(info.platform, "zv300") || strcmp(info.version, N3_TARGET)) {
        tg_ui_detail(ui, "N3 restore blocked", "Could not save and verify the backup.", 1);
        return 1;
    }
    tg_ui_message(ui, "N3 stock radio", "Backup verified. Aircraft must be off.");
    if (tg_ui_present(ui) != 0) return 1;
    if (tg_ui_dialog(ui, "Reflash " N3_TARGET "?",
                     "Experimental. Radio may fail. Keep goggles powered and aircraft off.",
                     "Restore", "Cancel", 1) != 1) return 0;
    tg_ui_message(ui, "Restoring N3 radio", "Keep goggles powered. Wait for the result.");
    if (tg_ui_present(ui) != 0) return 1;
    return show_result(ui, restore_stock());
}

int main(int argc, char **argv) {
    (void)argv;
    if (argc != 1 || !n3_device()) return 1;
    int lock = instance_lock();
    if (lock < 0) return 1;
    tg_ui *ui = tg_ui_open_popup("rc_bridge");
    int result = ui ? run_restore(ui) : 1;
    if (ui) tg_ui_close(ui);
    close(lock);
    return result;
}
