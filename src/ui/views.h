/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_VIEWS_H
#define RC_VIEWS_H

#include <stdbool.h>
#include <stdint.h>

#include "channels.h"
#include "config.h"
#include "input.h"
#include "sender.h"
#include "stock_fw.h"
#include "tg_ui.h"

/* One page: optional header Help pill (-1), a row of 6 switches (0), then the 13 SBUS channels (1..13). */
enum { RC_FOCUS_HELP = -1, RC_FOCUS_SWITCHES = 0, RC_FOCUS_ROWS = 1 + RC_OUT_CHANNELS };
/* A channel row has two cells: OK on Input learns it, OK on Direction flips it. */
typedef enum { RC_CELL_INPUT, RC_CELL_DIRECTION } rc_cell;
typedef enum { RC_SWITCH_MODE, RC_SWITCH_BLUETOOTH, RC_SWITCH_CONTROLLER, RC_SWITCH_FIRMWARE, RC_SWITCH_TAKEOVER, RC_SWITCH_RESET, RC_SWITCH_COUNT } rc_switch;
/* Firmware status reported by probe or install. */
typedef enum {
    RC_FW_UNKNOWN, RC_FW_STOCK, RC_FW_OK, RC_FW_FAILED,
    RC_FW_BUSY, RC_FW_DIAG_ERROR, RC_FW_REBOOT, RC_FW_UNVERIFIED
} rc_fw_state;

static inline bool rc_fw_needs_recheck(rc_fw_state state) {
    return state == RC_FW_BUSY || state == RC_FW_DIAG_ERROR;
}

typedef struct {
    const rc_input *input;
    const rc_config *cfg;
    const rc_plan *plan;
    rc_transport input_mode;       /* Selected transport: BLE or USB. */
    bool demo, bluetooth_on, takeover_on;
    bool connected;                /* A controller is live, here or in the relay. */
    bool system_link;              /* The saved controller is linked but not used here. */
    bool relay_unknown;
    bool relay_lost;               /* The relay lost the controller and is reconnecting. */
    int lost_s;
    rc_tx_state tx_state;
    int stick_mode;                /* Auto-detected payload[9]: 0x10 (O4/O3) or 0x0c (Avata/RC3). */
    uint64_t sent, failed;
    const char *air_unit;          /* Profile name while takeover is on. */
    rc_fw_state fw_state;          /* Result of the last firmware probe or install. */
    const char *fw_version;        /* Reported version string (e.g. "RCBR/2.4") or NULL. */
    int focus;                     /* RC_FOCUS_SWITCHES or 1 + output channel. */
    rc_switch selected_switch;
    rc_cell cell;                  /* Focused cell of the focused channel row. */
    int learning;                  /* Output channel being learned, -1 none. */
    int learn_seconds;             /* Left before learning gives up. */
    int flash;                     /* Output channel just set, -1 none. */
} rc_view_state;

void rc_view_main(tg_ui *ui, const rc_view_state *st);
/* A card over the page: progress, a notice, or the device list. */
void rc_view_card(tg_ui *ui, const char *title, const char *text, const char *hint);

typedef enum { RC_DEV_SAVED, RC_DEV_SCAN, RC_DEV_FOUND, RC_DEV_DISCONNECT, RC_DEV_FORGET } rc_dev_kind;
typedef struct {
    rc_dev_kind kind;
    int found;                     /* Index into the scan results for RC_DEV_FOUND. */
} rc_dev_entry;
enum { RC_DEV_ENTRIES = RC_MAX_DEVICES + 4 };

int rc_dev_entries(const rc_view_state *st, int found_count, rc_dev_entry out[RC_DEV_ENTRIES]);
void rc_view_devices(tg_ui *ui, const rc_view_state *st, const rc_ble_device *found,
                     int found_count, bool scanned, int selected);
void rc_view_fw_menu(tg_ui *ui, const rc_view_state *st, const rc_stock_fw_info *stock,
                     int selected);
enum { RC_HELP_PAGES = 5 };
void rc_view_help(tg_ui *ui, int page);

#endif
