/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * RC Bridge: connect a BLE HID or USB OTG HID controller and, once the user turns on RC takeover,
 * relay its channels to O4/O3 air units or Avata 2 through the custom nRF firmware.
 *
 * This is the UI program (rc_bridge). It never sends to the air unit: the RC takeover
 * switch starts the separate relay program (rc_relay, relay_main.c) and switching it OFF
 * stops it. Closing the UI leaves a running relay alone; reopening the UI shows it again.
 *
 *   app.c          state, main loop, cursor and learning
 *   views.c        the single page (switches, sticks, 13 SBUS channels) and its cards
 *   jobs.c         slow Bluetooth and firmware work off the UI thread
 *   relay_client.c starting, watching and stopping rc_relay
 *   channels.c     which input feeds which SBUS channel, shared by display and encoder
 *
 * One page with a cursor: the switch row on top, then CH1-13. OK on a channel learns it
 * from the next control moved on the radio. The relay starts on demand. A new UI starts with
 * Bluetooth OFF unless a relay is running. While takeover is ON the controller and the
 * channels are locked. The USB idle monitor in dji_glasses waits for requests.
 */
#include "instance.h"
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "ble_radio.h"
#include "channels.h"
#include "config.h"
#include "input.h"
#include "jobs.h"
#include "platform_guard.h"
#include "relay_client.h"
#include "sender.h"
#include "usb_awake.h"
#include <sys/socket.h>
#include <sys/un.h>
#include "tg_ui.h"
#include "tgc.h"
#include "views.h"
#ifdef RC_N3_CUSTOM
#include "../../n3/target.h"
#include "../../firmware/rc_commands.h"
#endif

static const char APP[] = "rc_bridge";
enum { ACTIVE_WAIT_MS = 10, IDLE_WAIT_MS = 40, FRAME_MS = 33, 
       LEARN_MS = 10000, FLASH_MS = 1200, SYSTEM_MS = 1000 };

typedef struct {
    tg_ui *ui;
    int instance_fd;                /* Keeps a second UI from starting. */
    int awake_fd;                   /* USB menu request, separate from the relay. */
    bool demo;

    rc_config cfg;
    rc_input input;
    rc_plan plan;
    rc_job job;
    rc_relay_client relay;          /* fd >= 0 while rc_relay runs (takeover ON). */
    rc_relay_status relay_status;   /* Last answer; `input` mirrors its channels. */
    bool relay_unknown;
    bool relay_lost;                /* The relay lost the controller and is reconnecting. */

    bool bluetooth_on;              /* The system's hci0 is up (read every SYSTEM_MS). */
    bool system_link;               /* The saved controller is linked, but not by this UI. */
    bool usb_manual_disconnect;     /* User manually disconnected USB; don't auto-reattach. */
    int64_t next_system;
    bool takeover_on;
    rc_fw_state fw_state;           /* Result of the last firmware probe or install. */
    char fw_version[24];            /* Reported firmware version (e.g. "RCBR/2.4"). */

    rc_ble_device found[RC_MAX_DEVICES];
    int found_count;
    bool scanned;

    int focus;                      /* RC_FOCUS_SWITCHES or 1 + output channel. */
    rc_switch selected_switch;
    rc_cell cell;
    bool devices_open;
    int dev_sel;
    bool fw_menu_open;
    int fw_sel;
    bool help_open;
    int help_page;
    bool has_stock_fw;
    rc_stock_fw_info stock_fw;
    int learning;                   /* Output channel being learned, -1 none. */
    int learn_base[RC_MAX_CHANNELS];
    int64_t learn_until;
    int flash;                      /* Output channel just set, -1 none. */
    int64_t flash_until;
    const char *notice_title;
    char notice[192];               /* Non-empty: shown until any key. */

    bool redraw;                    /* Draw on the next pass. */
    bool dirty;                     /* Live values changed; draw at most every FRAME_MS. */
    int64_t next_frame, next_query;
    bool leave;
    int result;
} app;

static void draw(app *a);
static void connect_saved(app *a);

/* ---- state changes ------------------------------------------------------ */

static void notify(app *a, const char *title, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->notice, sizeof a->notice, fmt, ap);
    va_end(ap);
    a->notice_title = title;
    a->redraw = true;
}

static bool diag_blocked(app *a, rc_diag_status status) {
    if (status == RC_DIAG_OK) return false;
    a->fw_version[0] = '\0';
    a->fw_state = status == RC_DIAG_BUSY ? RC_FW_BUSY : RC_FW_DIAG_ERROR;
    notify(a, rc_diag_problem(status), "%s", status == RC_DIAG_BUSY
           ? "Disable Look Up or other IMU mods, or close the app using this address. "
             "Select Firmware to check again."
           : "RC Bridge could not open the radio link. Select Firmware to check again.");
    return true;
}

static bool save_settings(app *a) {
    if (rc_config_save(&a->cfg)) return true;
    notify(a, "Settings not saved", "Could not write RC settings. Check device storage before enabling takeover.");
    return false;
}

static void sync_profile(app *a, rc_transport transport, const char *mac, const char *name) {
    if (a->demo) return;
    if (rc_config_select_profile(&a->cfg, transport, mac, name)) a->redraw = true;
}

static void usb_idle_sync(app *a) {
    bool need = !a->demo && a->cfg.input_mode == RC_TRANSPORT_USB;
    if (a->awake_fd >= 0) {
        struct pollfd p = {.fd = a->awake_fd};
        if (need && poll(&p, 1, 0) <= 0) return;
        close(a->awake_fd);
        a->awake_fd = -1;
    }
    if (need) a->awake_fd = rc_awake_open();
}

static bool usb_connect(app *a) {
    if (!rc_usb_connect(&a->input, NULL)) return false;
    sync_profile(a, RC_TRANSPORT_USB, a->input.mac, a->input.name);
    return true;
}

static void start_job(app *a, rc_job_kind kind) {
    if (!rc_job_start(&a->job, kind)) notify(a, rc_job_title(kind), "Cannot start a background task.");
    a->redraw = true;
}

static bool takeover_off(app *a);

static void relay_uncertain(app *a) {
    a->takeover_on = true;   /* Keep controls locked until the relay is accounted for. */
    a->relay_unknown = true;
    a->input.count = 0;
    a->redraw = true;
}

static bool relay_refresh(app *a) {
    rc_relay_status *st = &a->relay_status;
    if (a->relay.fd < 0 && !rc_relay_attach(&a->relay)) {
        if (errno == ECONNREFUSED) {
            a->takeover_on = a->relay_unknown = a->relay_lost = false;
            rc_close(&a->input);
            a->redraw = true;
        } else {
            relay_uncertain(a);
        }
        return false;
    }
    if (!rc_relay_query(&a->relay, st)) {
        relay_uncertain(a);
        return false;
    }
    a->relay_unknown = false;
    a->takeover_on = true;
    if (!st->sending) return takeover_off(a);
#ifdef RC_N3_CUSTOM
    if (st->tx_state == RC_TX_PROBE_FAILED) {
        if (takeover_off(a)) {
            a->fw_state = RC_FW_UNKNOWN;
            a->fw_version[0] = 0;
            notify(a, "RC takeover OFF", "Relay could not verify " RC_PROBE_REPLY ". Check Firmware.");
        }
        return false;
    }
#endif
    if (st->tx_state == RC_TX_DIAG_BUSY || st->tx_state == RC_TX_DIAG_ERROR) {
        if (takeover_off(a))
            diag_blocked(a, st->tx_state == RC_TX_DIAG_BUSY ? RC_DIAG_BUSY : RC_DIAG_ERROR);
        return false;
    }
    a->relay_lost = !st->linked;
    a->input.transport = (rc_transport)st->transport;
    a->cfg.input_mode = (rc_transport)st->transport;
    a->input.status = st->linked ? RC_CONNECTED : RC_WAITING;
    a->input.count = st->count;
    memcpy(a->input.channels, st->channels, st->count * sizeof st->channels[0]);
    snprintf(a->input.name, sizeof a->input.name, "%s", st->name);
    snprintf(a->input.mac, sizeof a->input.mac, "%s", st->mac);
    sync_profile(a, (rc_transport)st->transport, st->mac, st->name);
    if (st->fw_version[0]) {
        a->fw_state = RC_FW_OK;
        snprintf(a->fw_version, sizeof a->fw_version, "%s", st->fw_version);
    }
    return true;
}

/* The global switch OFF: stop rc_relay and take the controller back. */
static bool takeover_off(app *a) {
    if (!a->takeover_on) return true;
    if (!rc_relay_stop(&a->relay, &a->input)) {
        relay_uncertain(a);
        return false;
    }
    a->relay_unknown = false;
    a->takeover_on = false;
    a->relay_lost = false;
    if (a->input.fd < 0) {
        rc_close(&a->input);
        notify(a, "RC takeover OFF", "The controller is not connected. Select Controller to reconnect.");
    } else {
        sync_profile(a, a->input.transport, a->input.mac, a->input.name);
    }
    tgc_log('I', APP, "RC takeover OFF");
    a->redraw = true;
    return true;
}

/* The global switch ON: hand the controller to a new rc_relay. */
static bool takeover_on(app *a) {
    rc_plan_build(&a->plan, &a->input, &a->cfg);
    if (a->input.fd < 0) {
        notify(a, "RC takeover", "The controller disconnected. RC takeover stays OFF.");
        return false;
    }
    if (diag_blocked(a, rc_diag_check()) || !save_settings(a)) return false;
    if (a->input.transport == RC_TRANSPORT_USB) {
        usb_idle_sync(a);
        if (!rc_awake_ready(a->awake_fd, 1000)) {
            tgc_log('E', APP, "USB takeover blocked: idle prevention not confirmed");
            notify(a, "USB takeover blocked", "Cannot keep the goggles awake. Check the RC Bridge log.");
            return false;
        }
    }
    if (a->plan.status != RC_PLAN_OK ||
        !rc_relay_start(&a->relay, &a->input, RC_MODE_SEND)) {
        notify(a, "RC takeover", "The relay did not start. RC takeover stays OFF.");
        return false;
    }
    a->takeover_on = true;
    (void)relay_refresh(a);
    if (!a->takeover_on) return false;
    tgc_log('I', APP, "RC takeover ON");
    a->redraw = true;
    return true;
}

/* Only while the UI itself reads the controller (takeover OFF). */
static void controller_lost(app *a) {
    notify(a, "Controller disconnected", "Select Controller in the top row to reconnect.");
}

static void connect_to(app *a, const rc_ble_device *device) {
    if (!takeover_off(a)) return;
    a->job.target = *device;
    start_job(a, JOB_CONNECT);
}

static rc_view_state view_state(app *a) {
    int64_t now = tgc_mono_ms();
    rc_view_state st = {
        .input = &a->input, .cfg = &a->cfg, .plan = &a->plan, .demo = a->demo,
        .input_mode = a->cfg.input_mode,
        .bluetooth_on = a->bluetooth_on, .takeover_on = a->takeover_on,
        .system_link = a->system_link, .relay_unknown = a->relay_unknown,
        .relay_lost = a->takeover_on && a->relay_lost, .lost_s = (int)a->relay_status.lost_s,
        .connected = a->demo || a->takeover_on || a->input.fd >= 0,
        .air_unit = a->takeover_on ? "nRF firmware" : NULL,
        .fw_state = a->fw_state,
        .fw_version = a->fw_version,
        .focus = a->focus, .selected_switch = a->selected_switch, .cell = a->cell,
        .learning = a->learning,
        .learn_seconds = a->learning >= 0 ? (int)((a->learn_until - now + 999) / 1000) : 0,
        .flash = now < a->flash_until ? a->flash : -1,
    };
    st.tx_state = a->takeover_on ? (rc_tx_state)a->relay_status.tx_state : RC_TX_WAITING;
    st.stick_mode = a->takeover_on ? a->relay_status.stick_mode : 0;
    st.sent = a->takeover_on ? a->relay_status.sent : 0;
    st.failed = a->takeover_on ? a->relay_status.failed : 0;
    return st;
}

static int first_found_entry(app *a) {
    rc_view_state st = view_state(a);
    rc_dev_entry entries[RC_DEV_ENTRIES];
    int n = rc_dev_entries(&st, a->found_count, entries);
    for (int i = 0; i < n; ++i)
        if (entries[i].kind == RC_DEV_FOUND) return i;
    return 0;
}

static void reboot_notice(app *a) {
    notify(a, "Transfer accepted", "Power off the goggles, turn them back on and reopen RC Bridge "
           "to verify the running radio firmware.");
}

/* A transfer acknowledgement alone never sets RC_FW_OK or RC_FW_STOCK. */
static void firmware_result(app *a) {
    const rc_job *job = &a->job;
    a->fw_version[0] = '\0';
    a->fw_state = RC_FW_UNVERIFIED;
    switch (job->verification) {
    case RC_VERIFY_NONE:
    case RC_VERIFY_CONFIRMED:
        a->fw_state = job->ok ? RC_FW_OK : (job->fw_stock ? RC_FW_STOCK : RC_FW_UNKNOWN);
        snprintf(a->fw_version, sizeof a->fw_version, "%s", job->fw_version);
        if (job->verification == RC_VERIFY_CONFIRMED)
            notify(a, "Firmware verified", "The radio is running %s%s after reboot.",
                   job->fw_stock ? "stock DJI firmware " : "", job->fw_version);
        break;
    case RC_VERIFY_REBOOT:
        a->fw_state = RC_FW_REBOOT;
        reboot_notice(a);
        break;
    case RC_VERIFY_NO_REPLY:
        notify(a, "Firmware unverified", "No radio reply after reboot. Expected %s. "
               "Reopen RC Bridge to check again.", job->expected_version);
        break;
    case RC_VERIFY_MISMATCH:
        notify(a, "Firmware mismatch", "Expected %s. The radio reported %s%s. "
               "RC takeover stays off.", job->expected_version,
               job->fw_stock ? "stock " : "", job->fw_version);
        break;
    case RC_VERIFY_INCOMPLETE:
        notify(a, "Transfer unconfirmed", "The transfer result could not be recorded. "
               "Power-cycle the goggles and check the log before retrying.");
        break;
    case RC_VERIFY_UNAVAILABLE:
        notify(a, "Verification unavailable", "Could not access the boot ID or verification record. "
               "Check device storage and reopen RC Bridge.");
        break;
    case RC_TRANSFER_FAILED:
        a->fw_state = RC_FW_FAILED;
        notify(a, "Firmware transfer failed", "Radio state is unknown. Check the log before retrying.");
        break;
    }
}

static void job_finished(app *a, rc_job_kind kind) {
    rc_job *job = &a->job;
    a->redraw = true;
    if (kind == JOB_FW_PROBE && a->takeover_on) return;
    if (diag_blocked(a, job->diag)) return;
    switch (kind) {
    case JOB_NONE:
        break;
    case JOB_BT_START:
        a->bluetooth_on = job->ok;
        if (!job->ok)
            notify(a, "Bluetooth", "Bluetooth did not start. See the RC Bridge log.");
        break;
    case JOB_BT_STOP:
        a->bluetooth_on = false;
        a->found_count = 0;
        a->scanned = false;
        if (a->cfg.input_mode == RC_TRANSPORT_USB && !a->takeover_on &&
            a->input.fd < 0 && !a->usb_manual_disconnect) {
            if (usb_connect(a))
                notify(a, "USB mode", "Bluetooth turned off. Connected: %.32s", a->input.name);
            else
                notify(a, "USB mode", "Bluetooth turned off. Plug in your ELRS radio via USB-C and choose USB Joystick.");
        }
        break;
    case JOB_SCAN:
        memcpy(a->found, job->devices, sizeof a->found);
        a->found_count = job->count;
        a->scanned = true;
        a->dev_sel = first_found_entry(a);
        if (!job->ok)
            notify(a, "Bluetooth", "Bluetooth adapter not ready. Turn Bluetooth off and on.");
        break;
    case JOB_CONNECT:
        if (job->ok) {
            sync_profile(a, RC_TRANSPORT_BLE, job->target.mac_str, job->target.name);
            a->cfg.has_saved = true;
            memcpy(a->cfg.saved_addr, job->target.addr, sizeof a->cfg.saved_addr);
            a->cfg.saved_type = job->target.addr_type;
            snprintf(a->cfg.saved_mac, sizeof a->cfg.saved_mac, "%s", job->target.mac_str);
            snprintf(a->cfg.saved_name, sizeof a->cfg.saved_name, "%s", job->target.name);
            (void)save_settings(a);
            a->devices_open = false;
        } else {
            notify(a, "Connection failed",
                   "Could not connect to %.24s. Is it on and nearby?",
                   job->target.name);
        }
        break;
    case JOB_FW_PROBE:
        firmware_result(a);
#ifndef RC_N3_CUSTOM
        /* Discover and cache the goggles' own stock 1403 package while available. */
        a->has_stock_fw = rc_stock_fw_find(&a->stock_fw, true);
#endif
        break;
    case JOB_FW_CHECK:
        firmware_result(a);
        if (a->fw_state == RC_FW_OK)
            (void)takeover_on(a);
        else if (job->verification == RC_VERIFY_NONE)
            notify(a, "RC takeover",
                   job->fw_stock ? "Stock radio firmware detected. Install RC firmware first."
                                 : "No compatible RC firmware reply. Check radio status or reboot goggles.");
        break;
    case JOB_FW_INSTALL:
    case JOB_FW_RESTORE:
        firmware_result(a);
        break;
    }
}

/* ---- learning --------------------------------------------------------------- */

static void learn_stop(app *a) {
    a->learning = -1;
    a->redraw = true;
}

static void learn_start(app *a, int output) {
    if (a->takeover_on) {
        notify(a, "Channels locked", "Turn off RC takeover to change channels.");
        return;
    }
    if (a->input.fd < 0 && !a->demo) {
        notify(a, "No controller", "Connect a controller first: Controller in the top row.");
        return;
    }
    for (unsigned i = 0; i < a->input.count && i < RC_MAX_CHANNELS; ++i)
        a->learn_base[i] = a->input.channels[i].value;
    a->learning = output;
    a->learn_until = tgc_mono_ms() + LEARN_MS;
    a->redraw = true;
}

static void changed(app *a, int output) {
    if (!save_settings(a)) return;
    a->flash = output;
    a->flash_until = tgc_mono_ms() + FLASH_MS;
    a->redraw = true;
}

/* Called after each input update while learning. */
static void learn_poll(app *a) {
    if (a->learning < 0) return;
    if (tgc_mono_ms() >= a->learn_until) {
        learn_stop(a);
        notify(a, "Nothing learned", "No control moved far enough. Try again.");
        return;
    }
    bool decreased = false;
    int moved = rc_learn_detect(&a->input, a->learn_base, a->learning < RC_OUT_AUX, &decreased);
    if (moved < 0) return;
    int output = a->learning;
    learn_stop(a);
    /* Only the input: the direction stays what the Direction cell says. */
    rc_mapping_assign(&a->cfg, output, moved);
    changed(a, output);
    tgc_log('I', APP, "CH%d learned from input %d (moved %s)", output + 1, moved + 1,
            decreased ? "down" : "up");
}

/* OK on the Direction cell. */
static void flip_direction(app *a, int output) {
    if (a->takeover_on) {
        notify(a, "Channels locked", "Turn off RC takeover to change channels.");
        return;
    }
    a->cfg.reversed[output] = !a->cfg.reversed[output];
    changed(a, output);
    tgc_log('I', APP, "CH%d direction %s", output + 1, a->cfg.reversed[output] ? "Reversed" : "Normal");
}

/* ---- keys ----------------------------------------------------------------------- */

static void open_devices(app *a) {
    if (a->takeover_on) {
        notify(a, "Controller", "Turn off RC takeover before changing controllers.");
    } else if (!a->bluetooth_on) {
        notify(a, "Controller", "Turn on Bluetooth first.");
    } else {
        a->devices_open = true;
        a->dev_sel = 0;
        if (!a->scanned && !a->cfg.has_saved) start_job(a, JOB_SCAN);
    }
}

static void toggle_takeover(app *a) {
    if (a->takeover_on) {
        takeover_off(a);
    } else if (a->fw_state == RC_FW_REBOOT) {
        reboot_notice(a);
    } else if (a->input.fd < 0) {
        notify(a, "RC takeover", "Connect a controller first: Controller in the top row.");
    } else if (a->plan.status != RC_PLAN_OK) {
        char problem[128];
        rc_plan_problem(&a->plan, problem, sizeof problem);
        notify(a, "Check channels", "%s", problem);
    } else {
        start_job(a, JOB_FW_CHECK);
    }
}

/* Back to CH1-13 = inputs 1-13 (AETR + AUX 1-9), all Normal. The saved controller stays. */
static void reset_channels(app *a) {
    if (a->takeover_on) {
        notify(a, "Channels locked", "Turn off RC takeover to reset channels.");
        return;
    }
    int confirm = tg_ui_dialog(a->ui, "Reset all channels?",
        "CH1-13 go back to the controller's inputs 1-13 (Roll, Pitch, Throttle, Yaw, then AUX), "
        "all directions Normal. The saved controller is kept.", "Reset", "Cancel", 1);
    if (confirm < 0) { a->leave = true; return; }
    if (confirm == 0) return;
    rc_mapping_reset(&a->cfg);
    if (!save_settings(a)) return;
    tgc_log('I', APP, "Channels reset to default");
    notify(a, "Channels reset", "CH1-13 use inputs 1-13 again, all Normal.");
}

static void confirm_install_rcbr(app *a) {
    if (diag_blocked(a, rc_diag_check())) return;
    draw(a);                         /* The dialog opens over the current page. */
#ifdef RC_N3_CUSTOM
    if (tg_ui_present(a->ui) != 0 || a->fw_state != RC_FW_STOCK ||
        strcmp(a->fw_version, N3_TARGET)) return;
    int confirm = tg_ui_dialog(a->ui, "Install " RC_PROBE_REPLY "?",
        "DJI remotes will stop working. Recovery can fail. Keep power on and aircraft off.",
        "Install", "Cancel", 1);
#else
    (void)tg_ui_present(a->ui);
    bool have = a->fw_state == RC_FW_OK;
    int confirm = tg_ui_dialog(a->ui, have ? "Update RC firmware?" : "Install RC firmware?",
        "Experimental: flashes nRF52810 RC radio (~15-30s). Do NOT power off while flashing, "
        "then power-cycle goggles after completion. Stock DJI remotes stop working until "
        "restored in-app (from goggles backup) or via DJI Assistant 2 (aircraft must be disarmed).",
        have ? "Update" : "Install", "Cancel", 1);
#endif
    if (confirm < 0) a->leave = true;
    else if (confirm == 1) start_job(a, JOB_FW_INSTALL);
}

static void confirm_restore_stock(app *a) {
    if (!a->has_stock_fw || diag_blocked(a, rc_diag_check())) return;
    draw(a);
#ifdef RC_N3_CUSTOM
    if (tg_ui_present(a->ui) != 0) return;
    int confirm = tg_ui_dialog(a->ui, "Restore " N3_TARGET "?",
        "Experimental N3 recovery. Keep power on and aircraft off. Reboot after completion.",
        "Restore", "Cancel", 1);
#else
    (void)tg_ui_present(a->ui);
    char body[320];
    snprintf(body, sizeof body,
             "Flashes verified on-device stock DJI radio firmware v%s (%u B) onto nRF52810 "
             "(~40-60s). Do NOT power off while flashing, then power-cycle goggles after "
             "completion. Stock DJI remotes will work again; RC Bridge will need reinstalling to use BLE/USB.",
             a->stock_fw.version, a->stock_fw.raw_size);
    int confirm = tg_ui_dialog(a->ui, "Restore stock radio firmware?", body,
                               "Restore", "Cancel", 1);
#endif
    if (confirm < 0) a->leave = true;
    else if (confirm == 1) {
        a->job.stock_fw = a->stock_fw;
        start_job(a, JOB_FW_RESTORE);
    }
}

/* Flashing restarts the radio. Require takeover off and a matching build. */
static void install_firmware(app *a) {
    if (a->fw_state == RC_FW_REBOOT) {
        reboot_notice(a);
        return;
    }
    if (a->takeover_on) {
        notify(a, "Firmware", "Switch RC takeover OFF before changing radio firmware.");
        return;
    }
    if (rc_fw_needs_recheck(a->fw_state)) {
        /* Retry only the probe. Installation always needs a separate action. */
        start_job(a, JOB_FW_PROBE);
        return;
    }
#ifdef RC_N3_CUSTOM
    if (!n3_device() || diag_blocked(a, rc_diag_check())) return;
    bool install = a->fw_state == RC_FW_STOCK && !strcmp(a->fw_version, N3_TARGET);
    bool recover = a->fw_state == RC_FW_UNVERIFIED &&
                   a->job.verification == RC_VERIFY_NO_REPLY &&
                   !strcmp(a->job.expected_version, RC_PROBE_REPLY);
    if (!install && a->fw_state != RC_FW_OK && !recover) {
        start_job(a, JOB_FW_PROBE);
        return;
    }
    if (tg_ui_dialog(a->ui, "Verify N3 backup?",
            "Save and check the stock radio package before changing firmware.",
            "Verify", "Cancel", 1) != 1) return;
    a->has_stock_fw = rc_stock_fw_find(&a->stock_fw, true) &&
                      a->stock_fw.cache_verified && !strcmp(a->stock_fw.platform, "zv300") &&
                      !strcmp(a->stock_fw.version, N3_TARGET);
    if (!a->has_stock_fw) {
        notify(a, "Transfer blocked", "Cannot verify the N3 stock backup.");
        return;
    }
    if (install) confirm_install_rcbr(a);
    else confirm_restore_stock(a);
#else
    char detected[48] = {0};
    if (!rc_platform_flash_allowed(detected, sizeof detected)) {
        notify(a, "Unsupported goggles hardware",
               "Only DJI Goggles 3 (zv902) is currently supported (detected: %s). "
               "Radio flashing is disabled to prevent bricking.",
               detected[0] ? detected : "unknown");
        return;
    }
    if (diag_blocked(a, rc_diag_check())) return;
    a->has_stock_fw = rc_stock_fw_find(&a->stock_fw, true);
    if (a->fw_state != RC_FW_STOCK && a->has_stock_fw) {
        a->fw_menu_open = true;
        a->fw_sel = 0;
        a->redraw = true;
        return;
    }
    confirm_install_rcbr(a);
#endif
}

static void keys_fw_menu(app *a, int key) {
    if (key == TG_UI_BACK) {
        a->fw_menu_open = false;
        a->redraw = true;
        return;
    }
    if (key == TG_UI_UP && a->fw_sel > 0) --a->fw_sel;
    else if (key == TG_UI_DOWN && a->fw_sel < 1) ++a->fw_sel;
    else if (key == TG_UI_OK) {
        int sel = a->fw_sel;
        a->fw_menu_open = false;
        if (sel == 0) confirm_restore_stock(a);
        else confirm_install_rcbr(a);
    }
    a->redraw = true;
}

static void keys_switches(app *a, int key) {
    if (key == TG_UI_UP) a->focus = RC_FOCUS_HELP;
    else if (key == TG_UI_LEFT && a->selected_switch > 0) --a->selected_switch;
    else if (key == TG_UI_RIGHT) {
        if (a->selected_switch + 1 < RC_SWITCH_COUNT) ++a->selected_switch;
        else a->focus = RC_FOCUS_HELP;
    }
    else if (key == TG_UI_DOWN) a->focus = 1;
    else if (key == TG_UI_OK) {
        switch (a->selected_switch) {
        case RC_SWITCH_MODE:
            if (a->demo) break;
            if (a->takeover_on) {
                notify(a, "Input mode", "Switch RC takeover OFF to change input mode.");
                break;
            }
            rc_close(&a->input);
            a->usb_manual_disconnect = false;
            a->cfg.input_mode = a->cfg.input_mode == RC_TRANSPORT_USB ? RC_TRANSPORT_BLE : RC_TRANSPORT_USB;
            usb_idle_sync(a);
            if (a->cfg.input_mode == RC_TRANSPORT_USB) {
                if (a->bluetooth_on) {
                    /* Shut down Bluetooth cleanly so BLE and USB never coexist. */
                    (void)save_settings(a);
                    start_job(a, JOB_BT_STOP);
                } else if (usb_connect(a)) {
                    (void)save_settings(a);
                    notify(a, "USB mode", "Connected: %.32s", a->input.name);
                } else {
                    (void)save_settings(a);
                    notify(a, "USB mode", "Plug in your ELRS radio via USB-C and choose USB Joystick.");
                }
            } else {
                if (a->cfg.has_saved)
                    sync_profile(a, RC_TRANSPORT_BLE, a->cfg.saved_mac, a->cfg.saved_name);
                (void)save_settings(a);
                notify(a, "Bluetooth mode", "Turn Bluetooth ON and select Controller to connect.");
            }
            a->redraw = true;
            break;
        case RC_SWITCH_BLUETOOTH:
            if (a->demo) break;
            if (a->takeover_on) {
                notify(a, "Bluetooth locked", "Switch RC takeover OFF first.");
                break;
            }
            if (a->cfg.input_mode == RC_TRANSPORT_USB) {
                notify(a, "USB mode", "Bluetooth is unused in USB mode. Switch Mode to BLE first.");
                break;
            }
            if (a->bluetooth_on) start_job(a, JOB_BT_STOP);
            else start_job(a, JOB_BT_START);
            break;
        case RC_SWITCH_CONTROLLER:
            if (a->demo) break;
            if (a->cfg.input_mode == RC_TRANSPORT_USB) {
                if (a->takeover_on) {
                    notify(a, "Controller locked", "Switch RC takeover OFF first.");
                } else if (a->input.fd >= 0) {
                    rc_close(&a->input);
                    a->usb_manual_disconnect = true;
                    notify(a, "USB controller", "Disconnected. Select Controller to reconnect.");
                } else {
                    a->usb_manual_disconnect = false;
                    if (usb_connect(a))
                        notify(a, "USB controller", "Connected: %.32s", a->input.name);
                    else
                        notify(a, "No USB joystick",
                               "Connect your ELRS radio via USB-C and choose USB Joystick.");
                }
                a->redraw = true;
                break;
            }
            if (a->system_link && !a->takeover_on) connect_saved(a);   /* already linked: use it */
            else open_devices(a);
            break;
        case RC_SWITCH_FIRMWARE:
            if (!a->demo) install_firmware(a);
            break;
        case RC_SWITCH_TAKEOVER:
            if (!a->demo) toggle_takeover(a);
            break;
        case RC_SWITCH_RESET:
            reset_channels(a);
            break;
        case RC_SWITCH_COUNT:
            break;
        }
    }
    a->redraw = true;
}

static void keys_help_pill(app *a, int key) {
    if (key == TG_UI_DOWN || key == TG_UI_LEFT) {
        a->focus = RC_FOCUS_SWITCHES;
    } else if (key == TG_UI_OK) {
        a->help_open = true;
        a->help_page = 0;
    }
    a->redraw = true;
}

static void keys_rows(app *a, int key) {
    int output = a->focus - 1;
    if (key == TG_UI_UP) --a->focus;
    else if (key == TG_UI_DOWN && a->focus + 1 < RC_FOCUS_ROWS) ++a->focus;
    else if (key == TG_UI_LEFT) a->cell = RC_CELL_INPUT;
    else if (key == TG_UI_RIGHT) a->cell = RC_CELL_DIRECTION;
    else if (key == TG_UI_OK && a->cell == RC_CELL_INPUT) learn_start(a, output);
    else if (key == TG_UI_OK) flip_direction(a, output);
    a->redraw = true;
}

static void keys_devices(app *a, int key) {
    rc_view_state st = view_state(a);
    rc_dev_entry entries[RC_DEV_ENTRIES];
    int n = rc_dev_entries(&st, a->found_count, entries);
    if (a->dev_sel >= n) a->dev_sel = n - 1;
    a->redraw = true;
    if (key == TG_UI_BACK) {
        a->devices_open = false;
        return;
    }
    if (key == TG_UI_UP && a->dev_sel > 0) --a->dev_sel;
    else if (key == TG_UI_DOWN && a->dev_sel + 1 < n) ++a->dev_sel;
    if (key != TG_UI_OK) return;
    const rc_dev_entry *e = &entries[a->dev_sel];
    switch (e->kind) {
    case RC_DEV_SAVED:
        connect_saved(a);
        break;
    case RC_DEV_SCAN:
        start_job(a, JOB_SCAN);
        break;
    case RC_DEV_FOUND:
        connect_to(a, &a->found[e->found]);
        break;
    case RC_DEV_DISCONNECT:
        if (!takeover_off(a)) break;
        rc_close(&a->input);
        a->devices_open = false;
        break;
    case RC_DEV_FORGET:
        a->cfg.has_saved = false;
        a->cfg.saved_mac[0] = a->cfg.saved_name[0] = '\0';
        (void)save_settings(a);
        a->dev_sel = 0;
        break;
    }
}

static void connect_saved(app *a) {
    rc_ble_device saved = {.addr_type = a->cfg.saved_type};
    memcpy(saved.addr, a->cfg.saved_addr, sizeof saved.addr);
    snprintf(saved.mac_str, sizeof saved.mac_str, "%s", a->cfg.saved_mac);
    snprintf(saved.name, sizeof saved.name, "%s",
             a->cfg.saved_name[0] ? a->cfg.saved_name : a->cfg.saved_mac);
    connect_to(a, &saved);
}

/* Leaving the UI never stops a sending relay: only the RC takeover switch does. A connected
 * controller is handed to a holding relay on exit (main). */
static void go_back(app *a) {
    a->leave = true;
}

static void keys_help(app *a, int key) {
    if (key == TG_UI_BACK) {
        a->help_open = false;
    } else if (key == TG_UI_LEFT || key == TG_UI_UP) {
        if (a->help_page > 0) --a->help_page;
    } else if (key == TG_UI_RIGHT || key == TG_UI_DOWN) {
        if (a->help_page + 1 < RC_HELP_PAGES) ++a->help_page;
    } else if (key == TG_UI_OK) {
        a->help_page = (a->help_page + 1) % RC_HELP_PAGES;
    }
    a->redraw = true;
}

static void handle_key(app *a, int key) {
    if (key == TG_UI_EXIT) {
        a->leave = true;
        return;
    }
    if (a->job.kind != JOB_NONE) return;     /* Hold Back still leaves. */
    if (a->notice[0]) {
        a->notice[0] = '\0';
        a->redraw = true;
        return;
    }
    if (a->learning >= 0) {
        if (key == TG_UI_BACK) learn_stop(a);
        return;
    }
    if (a->help_open) keys_help(a, key);
    else if (a->devices_open) keys_devices(a, key);
    else if (a->fw_menu_open) keys_fw_menu(a, key);
    else if (key == TG_UI_BACK) go_back(a);
    else if (a->focus == RC_FOCUS_HELP) keys_help_pill(a, key);
    else if (a->focus == RC_FOCUS_SWITCHES) keys_switches(a, key);
    else keys_rows(a, key);
}

/* ---- drawing -------------------------------------------------------------- */

static void draw(app *a) {
    rc_view_state st = view_state(a);
    rc_view_main(a->ui, &st);
    if (a->help_open)
        rc_view_help(a->ui, a->help_page);
    else if (a->devices_open)
        rc_view_devices(a->ui, &st, a->found, a->found_count, a->scanned, a->dev_sel);
    else if (a->fw_menu_open && a->has_stock_fw)
        rc_view_fw_menu(a->ui, &st, &a->stock_fw, a->fw_sel);
    if (a->job.kind != JOB_NONE && (a->job.kind != JOB_FW_PROBE || rc_fw_needs_recheck(a->fw_state)))
        rc_view_card(a->ui, rc_job_title(a->job.kind), rc_job_text(a->job.kind), NULL);
    else if (a->notice[0])
        rc_view_card(a->ui, a->notice_title, a->notice, "Press any key");
}

static void demo_update(rc_input *input, unsigned tick) {
    static const unsigned start[] = {320, 250, 620, 740, 880, 0, 500, 1000, 650, 100, 700, 300, 180, 800};
    input->count = sizeof start / sizeof start[0];
    for (unsigned i = 0; i < input->count; ++i) {
        rc_channel *channel = &input->channels[i];
        channel->button = i >= 8;
        channel->min = 0;
        channel->max = channel->button ? 1 : 32767;
        unsigned phase = (tick * (11 + i * 3) + start[i]) % 2000;
        unsigned tri = phase <= 1000 ? phase : 2000 - phase;
        channel->value = channel->button ? (int)((phase / 500) % 2) : (int)(tri * 32767 / 1000);
        if (i < 8) snprintf(channel->label, sizeof channel->label, "Axis %u", i + 1);
        else snprintf(channel->label, sizeof channel->label, "BTN %u", i - 7);
    }
}

/* ---- main ------------------------------------------------------------------ */

/* The switches show the system, not what this UI remembers: hci0 up or down, and whether
 * the saved controller is linked (by an earlier process, say) without this UI using it. */
static void system_poll(app *a) {
    usb_idle_sync(a);
    bool up = rc_ble_radio_state() == 2;
    bool link = false;
    if (a->cfg.input_mode == RC_TRANSPORT_BLE && up && a->input.fd < 0 && !a->takeover_on && a->cfg.has_saved) {
        rc_ble_link links[8];
        int n = rc_ble_links(links, 8);
        for (int i = 0; i < n; ++i)
            if (strcmp(links[i].mac, a->cfg.saved_mac) == 0) link = true;
    }
    if (up != a->bluetooth_on || link != a->system_link) {
        if (!up && a->input.fd >= 0 && a->input.transport == RC_TRANSPORT_BLE) rc_close(&a->input);
        a->bluetooth_on = up;
        a->system_link = link;
        a->redraw = true;
    }
    /* Auto-attach USB OTG joystick when plugged in while in USB mode. */
    if (a->cfg.input_mode == RC_TRANSPORT_USB && a->input.fd < 0 &&
        !a->takeover_on && !a->usb_manual_disconnect) {
        if (usb_connect(a)) a->redraw = true;
    }
}

static void run(app *a) {
    while (!a->leave) {
        rc_job_kind finished = rc_job_poll(&a->job);
        if (finished != JOB_NONE) job_finished(a, finished);
        if (a->leave) break;

        bool busy = a->job.kind != JOB_NONE;
        bool owns_input = rc_job_owns_input(&a->job);
        int64_t now = tgc_mono_ms();
        if (!busy && !a->demo && now >= a->next_system) {
            system_poll(a);
            a->next_system = now + SYSTEM_MS;
        }

        if (a->demo) {
            demo_update(&a->input, (unsigned)(now / 16));
            a->dirty = true;
        } else if (a->takeover_on) {
            /* rc_relay reads the controller; show what it sends. */
            if (now >= a->next_query) {
                if (relay_refresh(a)) a->dirty = true;
                a->next_query = tgc_mono_ms() + (a->relay_unknown ? SYSTEM_MS : FRAME_MS);
            }
        } else if (!owns_input && a->input.fd >= 0 && rc_update(&a->input, 0)) {
            if (a->input.fd < 0) controller_lost(a);
            else a->dirty = true;
        }
        if (a->learning >= 0 && !owns_input) {
            if (a->input.fd < 0 && !a->demo) learn_stop(a);
            else learn_poll(a);
            a->dirty = true;
        }
        if (a->flash >= 0 && now >= a->flash_until) {
            a->flash = -1;
            a->redraw = true;
        }
        if (!owns_input) rc_plan_build(&a->plan, &a->input, &a->cfg);

        bool live = !busy && !a->notice[0];
        if (a->redraw || (a->dirty && live && now >= a->next_frame)) {
            draw(a);
            if (tg_ui_present(a->ui) < 0) {
                a->result = 1;
                break;
            }
            a->redraw = a->dirty = false;
            a->next_frame = now + FRAME_MS;
        }

        bool active = a->demo || busy || a->takeover_on || a->input.fd >= 0;
        int key = tg_ui_key(a->ui, active ? ACTIVE_WAIT_MS : IDLE_WAIT_MS);
        if (key != TG_UI_NONE) handle_key(a, key);
    }
}

/* Filesystem only. Do not initialize a controller, probe the radio, or
 * start the relay when all we need is the stock upgrade package. */
static int backup_stock(tg_ui *ui) {
    rc_stock_fw_info info = {0};
    char message[224];
    bool found = rc_stock_fw_find(&info, true);
    if (!found)
        snprintf(message, sizeof message, "No matching stock radio update was found.");
    else if (!info.cache_verified)
        snprintf(message, sizeof message, "Found radio v%s but could not verify the cached copy.",
                 info.version);
    else
        snprintf(message, sizeof message,
                 "Verified the cached %s radio update v%s (%u application bytes).",
                 info.platform, info.version, info.raw_size);

    if (ui) {
        (void)tg_ui_detail(ui, "Goggles N3 backup only", message, info.cache_verified ? 0 : 1);
    } else {
        fprintf(info.cache_verified ? stdout : stderr, "%s\n", message);
    }
    return info.cache_verified ? 0 : 1;
}

int main(int argc, char **argv) {
    static app a;   /* Large (channel tables); keep it off the stack. */
    a.awake_fd = -1;
#ifdef RC_N3_CUSTOM
    if (!n3_device()) return 1;
#endif
    if (argc == 2 && strcmp(argv[1], "--backup-stock") == 0) return backup_stock(NULL);
    a.demo = argc == 2 && strcmp(argv[1], "--demo") == 0;
    if (argc != 1 && !a.demo) {
        fprintf(stderr, "Usage: %s [--demo | --backup-stock]\n", argv[0]);
        return 2;
    }

    a.instance_fd = instance_lock();
    if (a.instance_fd < 0) return errno == EADDRINUSE ? 0 : 1;
    /* A popup card over the stock GUI: the full-screen VIDEO0 plane is the live view's. */
    a.ui = tg_ui_open_popup(APP);
    if (!a.ui) {
        close(a.instance_fd);
        return 1;
    }

#ifndef RC_N3_CUSTOM
    char platform[48];
    if (!a.demo && rc_detect_device_platform(platform, sizeof platform) &&
        strcmp(platform, "zv300") == 0) {
        int result = backup_stock(a.ui);
        tg_ui_close(a.ui);
        close(a.instance_fd);
        return result;
    }
#endif

    rc_config_load(&a.cfg);
    a.input = (rc_input){.fd = -1, .hci_fd = -1};
    a.job.input = &a.input;
    a.learning = a.flash = -1;
    a.relay.fd = -1;
    /* Check for a running relay FIRST so system_poll won't double-open a USB fd. */
    if (!a.demo) (void)relay_refresh(&a);
    if (!a.demo) system_poll(&a);
    if (!a.demo) {
        if (a.takeover_on) a.fw_state = RC_FW_OK;
        else if (!rc_fw_needs_recheck(a.fw_state)) (void)rc_job_start(&a.job, JOB_FW_PROBE);
    }
    a.redraw = true;

    run(&a);

    if (a.ui) tg_ui_close(a.ui);
    /* Keep the instance lock until exit, including the handoff to the relay. */
    rc_job_kind pending = rc_job_wait(&a.job);
    if (a.awake_fd >= 0) close(a.awake_fd);
    if (a.takeover_on) {
        rc_relay_release(&a.relay);         /* keeps relaying; Bluetooth stays on for it */
        return a.result;
    }
    /* A connected BLE controller stays connected via rc_relay hold (avoids 3 s reconnect).
     * USB reattaches in 1 ms on reopen, so no background hold process is needed. */
    if (!a.demo && a.input.fd >= 0 && a.input.transport == RC_TRANSPORT_BLE &&
        pending == JOB_NONE && rc_relay_start(&a.relay, &a.input, RC_MODE_HOLD)) {
        rc_relay_release(&a.relay);
        return a.result;
    }
    if (pending == JOB_BT_START) a.bluetooth_on = a.job.ok;
    else if (pending == JOB_BT_STOP) a.bluetooth_on = false;
    rc_close(&a.input);
    if (a.bluetooth_on) rc_ble_radio_stop();
    return a.result;
}
