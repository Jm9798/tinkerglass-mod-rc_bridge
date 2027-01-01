/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "views.h"
#include "s2_codec.h"
#include "../../firmware/rc_commands.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const uint32_t white = 0xffedf3f8, muted = 0xffa5b5c7, accent = 0xff62e4c5;
static const uint32_t warn = 0xffffb020, danger = 0xffe5484d, dim_text = 0xff5f6f82;
static const uint32_t panel = 0xff152336, row_bg = 0xff111d2e, well = 0xff0d1828, line = 0xff354961;
static const uint32_t glow = 0x5562e4c5, warn_glow = 0x55ffb020, flash_bg = 0x3362e4c5;

/*
 * The page is a popup card drawn by core.display over the stock GUI, not a full-screen
 * frame on the VIDEO0 plane: that plane carries the DJI live view, and holding it can keep
 * the picture from coming back (black screen after the air unit connects). The card's
 * place on the canvas is tg_ui's popup area (ui_internal.h POP_*).
 */
enum {
    CARD_X = 340, CARD_Y = 70, CARD_W = 1240, CARD_H = 940,
    LEFT = CARD_X + 32, RIGHT = CARD_X + CARD_W - 32, HINT_Y = CARD_Y + CARD_H - 44,
    SW_Y = CARD_Y + 100, SW_H = 80,
    BODY_Y = SW_Y + SW_H + 16,
    PAD_X = LEFT, PAD_W = 330,
    ROWS_X = PAD_X + PAD_W + 16, ROWS_W = RIGHT - ROWS_X, ROW_H = 43, ROW_INNER = 38,
    STICK_PAD = 140,
};

static void text_right(tg_ui *ui, int font, int right, int y, const char *s, uint32_t color) {
    tg_ui_text(ui, font, right - tg_ui_text_width(ui, font, s), y, s, color);
}

/* Word-wrapped text; returns the y below the last line. A zero color only measures. */
static int text_wrap(tg_ui *ui, int font, int x, int y, int width, const char *s, uint32_t color) {
    int lh = tg_ui_line_height(ui, font);
    char buf[384], out[384] = "";
    snprintf(buf, sizeof buf, "%s", s);
    char *save = NULL;
    for (char *word = strtok_r(buf, " ", &save); word; word = strtok_r(NULL, " ", &save)) {
        char next[384];
        snprintf(next, sizeof next, "%s%s%s", out, out[0] ? " " : "", word);
        if (out[0] && tg_ui_text_width(ui, font, next) > width) {
            if (color) tg_ui_text(ui, font, x, y, out, color);
            y += lh;
            snprintf(out, sizeof out, "%s", word);
        } else {
            snprintf(out, sizeof out, "%s", next);
        }
    }
    if (out[0]) {
        if (color) tg_ui_text(ui, font, x, y, out, color);
        y += lh;
    }
    return y;
}

static bool has_input(const rc_input *input, int index) {
    return index >= 0 && (unsigned)index < input->count;
}

static int scaled_value(const rc_channel *channel, int length) {
    int64_t span = (int64_t)channel->max - channel->min;
    int64_t offset = (int64_t)channel->value - channel->min;
    if (span <= 0 || offset <= 0) return 0;
    if (offset >= span) return length;
    return (int)((offset * length + span / 2) / span);
}

static void focus_ring(tg_ui *ui, int x, int y, int w, int h, int r, bool learning) {
    tg_ui_outline(ui, x - 5, y - 5, w + 10, h + 10, r + 5, 5, learning ? warn_glow : glow);
    tg_ui_outline(ui, x, y, w, h, r, 3, learning ? warn : accent);
}

/* ---- header and switches ---------------------------------------------------- */

enum { HELP_PILL_W = 116, HELP_PILL_GAP = 12 };

static void help_pill(tg_ui *ui, const rc_view_state *st) {
    bool focused = st->focus == RC_FOCUS_HELP;
    int x = RIGHT - HELP_PILL_W, y = CARD_Y + 30, h = 44;
    tg_ui_rect(ui, x, y, HELP_PILL_W, h, 12, focused ? panel : row_bg);
    if (focused) focus_ring(ui, x, y, HELP_PILL_W, h, 12, false);
    else tg_ui_outline(ui, x, y, HELP_PILL_W, h, 12, 2, line);
    const char *label = "? Help";
    int tw = tg_ui_text_width(ui, TG_FONT_SMALL, label);
    tg_ui_text(ui, TG_FONT_SMALL, x + (HELP_PILL_W - tw) / 2, y + 8, label,
               focused ? accent : white);
}

static void tx_badge(tg_ui *ui, const rc_view_state *st) {
    char text[96];
    const char *state;
    uint32_t color = muted;
    if (st->demo) state = "Demo input";
    else if (st->relay_unknown) { state = "Relay status unknown"; color = warn; }
    else if (!st->takeover_on) state = "Not sending";
    else if (st->relay_lost) { state = "Controller lost: NOT sending"; color = danger; }
    else if (st->tx_state == RC_TX_SENDING) {
        state = st->stick_mode == RC_STICK_MODE_O4 ? "Sending O4/O3" : "Sending Avata/RC3";
        color = accent;
    }
    else if (st->tx_state == RC_TX_READY) { state = "Host link open, no fresh input"; color = warn; }
    else if (st->tx_state == RC_TX_ERROR) { state = "Send error"; color = danger; }
    else { state = "Waiting for RC firmware"; color = warn; }
    if (st->takeover_on && st->failed)
        snprintf(text, sizeof text, "%s   TX %" PRIu64 "   errors %" PRIu64, state, st->sent, st->failed);
    else if (st->takeover_on)
        snprintf(text, sizeof text, "%s   TX %" PRIu64, state, st->sent);
    else
        snprintf(text, sizeof text, "%s", state);
    int w = tg_ui_text_width(ui, TG_FONT_SMALL, text) + 32;
    int x = RIGHT - HELP_PILL_W - HELP_PILL_GAP - w, y = CARD_Y + 30;
    tg_ui_rect(ui, x, y, w, 44, 12, panel);
    tg_ui_outline(ui, x, y, w, 44, 12, 2, color == muted ? line : color);
    tg_ui_text(ui, TG_FONT_SMALL, x + 16, y + 8, text, color);
}

static void draw_switch(tg_ui *ui, const rc_view_state *st, rc_switch which, int x, int w) {
    static const char *const labels[RC_SWITCH_COUNT] = {"Mode", "Bluetooth", "Controller", "Firmware", "RC takeover", "Channels"};
    char value[64];
    uint32_t color = muted;
    bool link = st->connected;
    bool usb = st->input_mode == RC_TRANSPORT_USB;
    switch (which) {
    case RC_SWITCH_MODE:
        snprintf(value, sizeof value, "%s", usb ? "USB" : "BLE");
        color = st->takeover_on ? muted : accent;
        break;
    case RC_SWITCH_BLUETOOTH:
        if (usb) {
            snprintf(value, sizeof value, "Unused");
            color = dim_text;
        } else {
            snprintf(value, sizeof value, "%s", st->bluetooth_on ? "ON" : "OFF");
            if (st->bluetooth_on) color = accent;
        }
        break;
    case RC_SWITCH_CONTROLLER:
        if (st->demo) snprintf(value, sizeof value, "Demo");
        else if (st->relay_unknown) { snprintf(value, sizeof value, "Unknown"); color = warn; }
        else if (st->relay_lost) { snprintf(value, sizeof value, "Reconnecting..."); color = danger; }
        else if (link) { snprintf(value, sizeof value, "%.15s", st->input->name); color = accent; }
        else if (usb) { snprintf(value, sizeof value, "Plug USB..."); color = warn; }
        else if (st->system_link) {
            snprintf(value, sizeof value, "%.8s (linked)", st->cfg->saved_name[0] ? st->cfg->saved_name : "Saved");
            color = warn;
        }
        else snprintf(value, sizeof value, "%s", st->bluetooth_on ? "Choose..." : "Not connected");
        break;
    case RC_SWITCH_FIRMWARE:
        if (st->fw_state == RC_FW_OK) {
            snprintf(value, sizeof value, "%s",
                     (st->fw_version && st->fw_version[0]) ? st->fw_version : "Installed");
            color = accent;
        }
        else if (st->fw_state == RC_FW_STOCK) {
            if (st->fw_version && st->fw_version[0]) {
                snprintf(value, sizeof value, "%s", st->fw_version);
                color = warn;
            } else {
                snprintf(value, sizeof value, "Stock fw");
                color = muted;
            }
        }
        else if (st->fw_state == RC_FW_BUSY) { snprintf(value, sizeof value, "0x1E07 busy"); color = warn; }
        else if (st->fw_state == RC_FW_DIAG_ERROR) { snprintf(value, sizeof value, "Check failed"); color = warn; }
        else if (st->fw_state == RC_FW_REBOOT) { snprintf(value, sizeof value, "Reboot"); color = warn; }
        else if (st->fw_state == RC_FW_UNVERIFIED) { snprintf(value, sizeof value, "Unverified"); color = danger; }
        else if (st->fw_state == RC_FW_FAILED) { snprintf(value, sizeof value, "Transfer failed"); color = danger; }
        else { snprintf(value, sizeof value, "DFU / None"); color = warn; }
        break;
    case RC_SWITCH_TAKEOVER:
        if (st->relay_unknown) { snprintf(value, sizeof value, "Unknown"); color = warn; break; }
        snprintf(value, sizeof value, "%s", st->takeover_on ? "ON" : "OFF");
        if (st->takeover_on) color = accent;
        break;
    case RC_SWITCH_RESET:
        snprintf(value, sizeof value, "Reset");
        color = st->takeover_on ? dim_text : white;
        break;
    case RC_SWITCH_COUNT:
        return;
    }
    bool focused = st->focus == RC_FOCUS_SWITCHES && st->selected_switch == which;
    tg_ui_rect(ui, x, SW_Y, w, SW_H, 16, focused ? panel : row_bg);
    if (focused) focus_ring(ui, x, SW_Y, w, SW_H, 16, false);
    tg_ui_text(ui, TG_FONT_SMALL, x + 16, SW_Y + 6, labels[which], muted);
    if (which == RC_SWITCH_CONTROLLER && !st->takeover_on) {
        if (usb)
            text_right(ui, TG_FONT_SMALL, x + w - 16, SW_Y + 6, link ? "OK: disc" : "OK: scan",
                       focused ? accent : dim_text);
        else if (st->bluetooth_on)
            text_right(ui, TG_FONT_SMALL, x + w - 16, SW_Y + 6, st->system_link && !link ? "OK: use" : "OK: list",
                       focused ? accent : dim_text);
    }
    if (which == RC_SWITCH_FIRMWARE && !st->takeover_on && st->fw_state != RC_FW_REBOOT)
        text_right(ui, TG_FONT_SMALL, x + w - 16, SW_Y + 6,
#ifdef RC_N3_CUSTOM
                   st->fw_state == RC_FW_OK ? "Stock" : st->fw_state == RC_FW_STOCK ? "Set" : "Check",
#else
                   rc_fw_needs_recheck(st->fw_state) ? "Retry" : st->fw_state == RC_FW_OK ? "Upd" : "Set",
#endif
                   focused ? accent : dim_text);
    int max_w = w - 32;
    size_t vlen = strlen(value);
    while (vlen > 1 && tg_ui_text_width(ui, TG_FONT_STRONG, value) > max_w) {
        value[--vlen] = '\0';
        if (vlen >= 2) value[vlen - 1] = '.';
    }
    tg_ui_text(ui, TG_FONT_STRONG, x + 16, SW_Y + 34, value, color);
}

/* ---- sticks and status (left column) ------------------------------------------ */

static void draw_pad(tg_ui *ui, const rc_view_state *st, int x, int y, const char *title,
                     rc_stick horizontal, rc_stick vertical) {
    enum { SIZE = STICK_PAD, PAD = 14 };
    int cx = x + SIZE / 2, cy = y + SIZE / 2, span = SIZE - 2 * PAD;
    tg_ui_rect(ui, x, y, SIZE, SIZE, 16, well);
    tg_ui_outline(ui, x, y, SIZE, SIZE, 16, 2, line);
    tg_ui_rect(ui, x + PAD, cy, span, 2, 0, line);
    tg_ui_rect(ui, cx, y + PAD, 2, span, 0, line);
    tg_ui_outline(ui, cx - 12, cy - 12, 24, 24, 12, 2, line);
    int h = st->plan->source[horizontal], v = st->plan->source[vertical];
    if (has_input(st->input, h) || has_input(st->input, v)) {
        int dx = has_input(st->input, h) ? scaled_value(&st->input->channels[h], span) : span / 2;
        int dy = has_input(st->input, v) ? scaled_value(&st->input->channels[v], span) : span / 2;
        if (st->plan->inverted[horizontal]) dx = span - dx;
        int px = x + PAD + dx;
        int py = y + PAD + (st->plan->inverted[vertical] ? dy : span - dy);
        tg_ui_rect(ui, px - 14, py - 14, 28, 28, 14, 0xff234957);
        tg_ui_rect(ui, px - 10, py - 10, 20, 20, 10, accent);
        tg_ui_rect(ui, px - 3, py - 3, 6, 6, 3, well);
    }
    int tw = tg_ui_text_width(ui, TG_FONT_SMALL, title);
    tg_ui_text(ui, TG_FONT_SMALL, cx - tw / 2, y + SIZE + 6, title, muted);
}

static void draw_status(tg_ui *ui, const rc_view_state *st, int x, int y, int w) {
    char text[160];
    if (st->learning >= 0) {
        int out = st->learning;
        static const char *const push[RC_STICK_COUNT] = {
            "Move the right stick left and right", "Move the right stick up and down",
            "Move the left stick up and down", "Move the left stick left and right"};
        snprintf(text, sizeof text, "Learning %s %s", rc_output_tag(out), rc_output_name(out));
        y = text_wrap(ui, TG_FONT_BODY, x, y, w, text, warn) + 6;
        y = text_wrap(ui, TG_FONT_BODY, x, y, w,
                      out < RC_OUT_AUX ? push[out]
                      : out == RC_OUT_DIAL ? "Move the dial, slider or switch you want"
                                           : "Flip the switch or press the button you want",
                      white);
        snprintf(text, sizeof text, "Back: cancel  (%d s)", st->learn_seconds);
        y = text_wrap(ui, TG_FONT_SMALL, x, y + 10, w, text, muted);
        (void)text_wrap(ui, TG_FONT_SMALL, x, y + 8, w,
                        "Learning sets the input only. Set the direction in the Direction cell.", dim_text);
        return;
    }
    const rc_input *in = st->input;
    if (st->relay_unknown) {
        (void)text_wrap(ui, TG_FONT_BODY, x, y, w, "Checking relay status. Channels are locked.", warn);
        return;
    }
    if (st->relay_lost) {
        snprintf(text, sizeof text, "Controller lost %d s ago", st->lost_s);
        y = text_wrap(ui, TG_FONT_BODY, x, y, w, text, danger);
        (void)text_wrap(ui, TG_FONT_SMALL, x, y + 4, w,
#ifdef RC_N3_CUSTOM
                        "Stick output stopped. Output resumes on fresh input after reconnection. "
                        "Aircraft response is unverified.", warn);
#else
                        "Nothing is sent, so the flight controller is in failsafe. Reconnecting "
                        "automatically; sending resumes when the controller is back.", warn);
#endif
        return;
    }
    if (st->connected) {
        y = text_wrap(ui, TG_FONT_BODY, x, y, w, st->demo ? "Demo input" : in->name[0] ? in->name : "Controller", white);
        snprintf(text, sizeof text, "%u inputs%s%s", in->count, in->mac[0] ? " | " : "", in->mac);
        y = text_wrap(ui, TG_FONT_SMALL, x, y + 4, w, text, muted);
    } else if (st->input_mode == RC_TRANSPORT_USB) {
        y = text_wrap(ui, TG_FONT_BODY, x, y, w,
                      in->status == RC_NO_ACCESS ? "USB access denied" : "Waiting for USB radio", warn);
        y = text_wrap(ui, TG_FONT_SMALL, x, y + 4, w,
                      "Plug in your ELRS radio via USB-C and choose USB Joystick.", muted);
    } else {
        y = text_wrap(ui, TG_FONT_BODY, x, y, w,
                      !st->bluetooth_on ? "Bluetooth is OFF"
                      : st->system_link ? "Controller linked, not in use"
                      : in->status == RC_NO_ACCESS ? "Bluetooth access denied"
                      : "No controller connected", st->system_link ? warn : muted);
        y = text_wrap(ui, TG_FONT_SMALL, x, y + 4, w,
                      !st->bluetooth_on ? "Select Bluetooth above and press OK."
                      : st->system_link ? "The system still holds its link. Select Controller and press OK to use it."
                                        : "Select Controller above and press OK.", muted);
    }

    if (st->plan->status == RC_PLAN_CONFLICT || st->plan->status == RC_PLAN_MISSING_AXIS) {
        rc_plan_problem(st->plan, text, sizeof text);
        y = text_wrap(ui, TG_FONT_SMALL, x, y + 12, w, text, warn);
    }
    if (st->takeover_on) {
        snprintf(text, sizeof text, "Relay program running: %s. Channels are locked. "
                 "Turn RC takeover OFF to stop it.", st->air_unit ? st->air_unit : "air unit");
        (void)text_wrap(ui, TG_FONT_SMALL, x, y + 12, w, text, accent);
    }
}

static void draw_channel_guide(tg_ui *ui, const rc_view_state *st, int x, int y, int w, int h) {
    static const char *const help[RC_OUT_CHANNELS] = {
        "Aileron (right stick L/R). Center 1500 us (O4: 992 / DJI: 1024).",
        "Elevator (right stick U/D). Center 1500 us (O4: 992 / DJI: 1024).",
        "Throttle (left stick U/D). Min 988/1000 us (O4: 172 / DJI: 364).",
        "Rudder (left stick L/R). Center 1500 us (O4: 992 / DJI: 1024).",
        "RC3 Mode switch (N/S/M). Use 3-pos switch. Also O4 AUX 1.",
        "RC3 Start/Stop. 2x press: arm or stop motors (M mode). Use momentary btn. Also O4 AUX 2.",
        "O4 SBUS AUX 3 (Betaflight). Unused by stock DJI RC3.",
        "O4 SBUS AUX 4 (Betaflight). Unused by stock DJI RC3.",
        "O4 SBUS AUX 5 (Betaflight). Unused by stock DJI RC3.",
        "RC3 C1 custom button. Short press (LOW->HIGH). Use momentary btn. Also O4 AUX 6.",
        "RC3 right 3-pos switch (gimbal preset angles). Use 3-pos switch. Also O4 AUX 7.",
        "O4 SBUS AUX 8 (Betaflight). Unused by stock DJI RC3.",
        "O4 SBUS AUX 9 (Betaflight). Unused by stock DJI RC3.",
        "RC3 left wheel (smooth gimbal tilt). Use slider or dial. Unmapped stays centered.",
        "RC3 Brake / RTH. 1x press: brake / cancel. Hold 2s (in flight + GPS): RTH. Use momentary btn.",
        "RC3 Record button. Each press (OFF->ON) toggles start / stop rec. Use momentary btn.",
    };
    tg_ui_rect(ui, x, y, w, h, 12, well);
    tg_ui_outline(ui, x, y, w, h, 12, 1, line);
    int tx = x + 12, tw = w - 24, ty = y + 10;
    int lh = tg_ui_line_height(ui, TG_FONT_SMALL);
    if (st->focus >= 1 && st->focus <= RC_OUT_CHANNELS) {
        int out = st->focus - 1;
        char title[48];
        snprintf(title, sizeof title, "%s  %s", rc_output_tag(out), rc_output_name(out));
        tg_ui_text(ui, TG_FONT_SMALL, tx, ty, title, accent);
        (void)text_wrap(ui, TG_FONT_SMALL, tx, ty + lh + 6, tw, help[out], muted);
    } else {
        tg_ui_text(ui, TG_FONT_SMALL, tx, ty, "RC3 / Avata 2 Guide", accent);
        ty += lh + 4;
        tg_ui_text(ui, TG_FONT_SMALL, tx, ty, "CH5: Mode N/S/M (3-pos)", muted); ty += lh;
        tg_ui_text(ui, TG_FONT_SMALL, tx, ty, "CH6: Start/Stop (2x btn)", muted); ty += lh;
        tg_ui_text(ui, TG_FONT_SMALL, tx, ty, "CH10: C1   CH11: Cam3", muted); ty += lh;
        tg_ui_text(ui, TG_FONT_SMALL, tx, ty, "Dial: Gimbal tilt wheel", muted); ty += lh;
        tg_ui_text(ui, TG_FONT_SMALL, tx, ty, "Pause:1x/Hold2s  Rec:1x", muted);
    }
}

/* ---- the 16 channel rows -------------------------------------------------------- */

static void draw_cell(tg_ui *ui, int x, int y, int w, int h, const char *text, uint32_t color,
                      bool row_focused, bool focused, bool learning) {
    if (row_focused) tg_ui_rect(ui, x, y, w, h, 10, well);
    if (focused) focus_ring(ui, x, y, w, h, 10, learning);
    int ty = y + (h - tg_ui_line_height(ui, TG_FONT_SMALL)) / 2;
    tg_ui_text(ui, TG_FONT_SMALL, x + 14, ty, text, color);
}

static void draw_row(tg_ui *ui, const rc_view_state *st, int out, int y) {
    enum { CELL_IN_X = 262, CELL_IN_W = 154, CELL_DIR_X = 424, CELL_DIR_W = 116,
           BAR_X = 552, BAR_W = 148, CELL_PAD = 3 };
    bool row_focused = st->focus == 1 + out, learning = st->learning == out;
    int src = st->plan->source[out];
    bool live = has_input(st->input, src);
    bool stick = out < RC_OUT_AUX, dial = out == RC_OUT_DIAL, btn = out >= RC_OUT_PAUSE;
    bool rc3_mapped = stick || out == 4 || out == 5 || out == 9 || out == 10 || out >= RC_OUT_SBUS;
    bool reversed = st->plan->inverted[out];
    int x = ROWS_X;

    tg_ui_rect(ui, x, y, ROWS_W, ROW_INNER, 10, row_focused || learning ? panel : row_bg);
    if (st->flash == out) tg_ui_rect(ui, x, y, ROWS_W, ROW_INNER, 10, flash_bg);
    if (row_focused || learning) tg_ui_outline(ui, x, y, ROWS_W, ROW_INNER, 10, 2, line);

    char source[48], value[16] = "--";
    int sy = y + (ROW_INNER - tg_ui_line_height(ui, TG_FONT_SMALL)) / 2;
    uint32_t tag_color = row_focused ? accent : (out >= RC_OUT_SBUS ? warn : white);
    tg_ui_text(ui, TG_FONT_SMALL, x + 12, sy, rc_output_tag(out), tag_color);
    tg_ui_text(ui, TG_FONT_SMALL, x + 84, sy, rc_output_name(out), rc3_mapped ? white : muted);

    if (learning) snprintf(source, sizeof source, "Listening...");
    else if (live) snprintf(source, sizeof source, "%s", st->input->channels[src].label);
    else if (src >= 0 && st->input->count) snprintf(source, sizeof source, "In %d missing", src + 1);
    else if (src >= 0) snprintf(source, sizeof source, "Input %d", src + 1);
    else snprintf(source, sizeof source, "None");
    int ch_h = ROW_INNER - 2 * CELL_PAD;
    draw_cell(ui, x + CELL_IN_X, y + CELL_PAD, CELL_IN_W, ch_h, source,
              learning ? warn : live ? white : (stick && st->input->count ? warn : dim_text),
              row_focused, row_focused && st->cell == RC_CELL_INPUT, learning);
    draw_cell(ui, x + CELL_DIR_X, y + CELL_PAD, CELL_DIR_W, ch_h, reversed ? "Reversed" : "Normal",
              reversed ? warn : (row_focused ? white : dim_text),
              row_focused, row_focused && st->cell == RC_CELL_DIRECTION && !learning, false);

    int bx = x + BAR_X, by = y + ROW_INNER / 2;
    if (stick || dial) {
        tg_ui_rect(ui, bx, by - 3, BAR_W, 6, 3, line);
        tg_ui_rect(ui, bx + BAR_W / 2 - 1, by - 8, 2, 16, 0, line);
        if (live) {
            int fill;
            if (stick) {
                bool o4 = st->takeover_on && st->stick_mode == RC_STICK_MODE_O4;
                int us = o4 ? rc_stick_us_sbus(&st->input->channels[src], reversed)
                            : rc_stick_us(&st->input->channels[src], reversed);
                fill = (rc_stick_raw(&st->input->channels[src], reversed) - RC_DJI_MIN) * BAR_W /
                       (RC_DJI_MAX - RC_DJI_MIN);
                snprintf(value, sizeof value, "%d", us);
            } else {
                int raw = rc_dial_raw(&st->input->channels[src], reversed);
                fill = (raw - RC_DIAL_MIN) * BAR_W / (RC_DIAL_MAX - RC_DIAL_MIN);
                int pct = ((raw - RC_DIAL_MID) * 100) / (RC_DIAL_MAX - RC_DIAL_MID);
                snprintf(value, sizeof value, "%+d%%", pct);
            }
            tg_ui_rect(ui, bx, by - 3, fill, 6, 3, accent);
            tg_ui_rect(ui, bx + fill - 3, by - 9, 6, 18, 3, accent);
        } else if (dial) {
            snprintf(value, sizeof value, "MID");
        }
    } else if (btn) {
        bool active = live && rc_button_active(&st->input->channels[src], reversed);
        int seg = (BAR_W - 8) / 2;
        tg_ui_rect(ui, bx, by - 6, seg, 12, 6, (live && !active) ? accent : line);
        tg_ui_rect(ui, bx + seg + 8, by - 6, seg, 12, 6, active ? warn : line);
        if (live) snprintf(value, sizeof value, "%s", active ? "ON" : "OFF");
    } else {
        static const char *const levels[3] = {"LOW", "MID", "HIGH"};
        int level = live ? rc_aux_level(&st->input->channels[src], reversed) : -1;
        int seg = (BAR_W - 2 * 8) / 3;
        for (int i = 0; i < 3; ++i)
            tg_ui_rect(ui, bx + i * (seg + 8), by - 6, seg, 12, 6, i == level ? accent : line);
        if (live) snprintf(value, sizeof value, "%s", levels[level]);
    }
    text_right(ui, TG_FONT_SMALL, x + ROWS_W - 14, sy, value, live ? accent : dim_text);
}

void rc_view_main(tg_ui *ui, const rc_view_state *st) {
    /* Only the card is shown; the rest of the canvas stays transparent. */
    memset(tg_ui_pixels(ui), 0, (size_t)TG_UI_W * TG_UI_H * 4);
    tg_ui_rect(ui, CARD_X, CARD_Y, CARD_W, CARD_H, 28, 0xff0d1726);
    tg_ui_outline(ui, CARD_X, CARD_Y, CARD_W, CARD_H, 28, 2, line);
    tg_ui_text(ui, TG_FONT_TITLE, LEFT, CARD_Y + 20, "RC Bridge", white);
    tx_badge(ui, st);
    help_pill(ui, st);

    enum { GAP = 14, SW_MODE = 120, SW_BT = 150, SW_FW = 240, SW_TAKEOVER = 175, SW_RESET = 135 };
    int sw_controller = RIGHT - LEFT - SW_MODE - SW_BT - SW_FW - SW_TAKEOVER - SW_RESET - 5 * GAP;
    int sx = LEFT;
    draw_switch(ui, st, RC_SWITCH_MODE, sx, SW_MODE);            sx += SW_MODE + GAP;
    draw_switch(ui, st, RC_SWITCH_BLUETOOTH, sx, SW_BT);         sx += SW_BT + GAP;
    draw_switch(ui, st, RC_SWITCH_CONTROLLER, sx, sw_controller); sx += sw_controller + GAP;
    draw_switch(ui, st, RC_SWITCH_FIRMWARE, sx, SW_FW);          sx += SW_FW + GAP;
    draw_switch(ui, st, RC_SWITCH_TAKEOVER, sx, SW_TAKEOVER);    sx += SW_TAKEOVER + GAP;
    draw_switch(ui, st, RC_SWITCH_RESET, sx, SW_RESET);

    tg_ui_rect(ui, PAD_X, BODY_Y, PAD_W, RC_OUT_CHANNELS * ROW_H - (ROW_H - ROW_INNER), 16, row_bg);
    tg_ui_text(ui, TG_FONT_SMALL, PAD_X + 16, BODY_Y + 8, "Sticks  (Mode 2)", muted);
    draw_pad(ui, st, PAD_X + 16, BODY_Y + 46, "Left", RC_YAW, RC_THROTTLE);
    draw_pad(ui, st, PAD_X + PAD_W - 16 - STICK_PAD, BODY_Y + 46, "Right", RC_ROLL, RC_PITCH);
    tg_ui_rect(ui, PAD_X + 16, BODY_Y + 232, PAD_W - 32, 2, 0, line);
    draw_status(ui, st, PAD_X + 16, BODY_Y + 248, PAD_W - 32);
    int pad_h = RC_OUT_CHANNELS * ROW_H - (ROW_H - ROW_INNER);
    draw_channel_guide(ui, st, PAD_X + 12, BODY_Y + pad_h - 216, PAD_W - 24, 204);

    for (int out = 0; out < RC_OUT_CHANNELS; ++out) draw_row(ui, st, out, BODY_Y + out * ROW_H);

    const char *hint;
    if (st->learning >= 0) hint = "Move the control on your radio    Back: cancel";
    else if (st->focus == RC_FOCUS_HELP)
        hint = "OK: open User Guide   Down: back to switches   Back: close";
    else if (st->focus == RC_FOCUS_SWITCHES)
        hint = st->takeover_on ? "Up: Help   Left/Right: choose   OK: switch   Down: channels   Back: live view"
                               : "Up: Help   Left/Right: choose   OK: switch or open   Down: channels   Back: close";
    else if (st->takeover_on)
        hint = "Up/Down: move   Channels locked while RC takeover is ON   Back: live view";
    else if (st->cell == RC_CELL_INPUT)
        hint = "Up/Down: channel   Left/Right: Input / Direction   OK: learn   Back: close";
    else hint = "Up/Down: channel   Left/Right: Input / Direction   OK: Normal / Reversed   Back: close";
    tg_ui_text(ui, TG_FONT_SMALL, LEFT, HINT_Y, hint, muted);
}

/* ---- cards ----------------------------------------------------------------------- */

static void backdrop(tg_ui *ui) {
    tg_ui_rect(ui, 0, 0, TG_UI_W, TG_UI_H, 0, 0xb0060b12);
}

void rc_view_card(tg_ui *ui, const char *title, const char *text, const char *hint) {
    enum { W = 1000, X = (TG_UI_W - W) / 2, Y = 330, PADDING = 48 };
    backdrop(ui);
    int text_h = text_wrap(ui, TG_FONT_BODY, 0, 0, W - 2 * PADDING, text, 0);
    int h = PADDING * 2 + tg_ui_line_height(ui, TG_FONT_STRONG) + 20 + text_h +
            (hint ? 20 + tg_ui_line_height(ui, TG_FONT_SMALL) : 0);
    tg_ui_rect(ui, X, Y, W, h, 24, panel);
    tg_ui_outline(ui, X, Y, W, h, 24, 2, line);
    tg_ui_text(ui, TG_FONT_STRONG, X + PADDING, Y + PADDING, title, white);
    int y = text_wrap(ui, TG_FONT_BODY, X + PADDING, Y + PADDING + tg_ui_line_height(ui, TG_FONT_STRONG) + 20,
                      W - 2 * PADDING, text, muted);
    if (hint) tg_ui_text(ui, TG_FONT_SMALL, X + PADDING, y + 20, hint, dim_text);
}

static bool connected_to_saved(const rc_input *input, const rc_config *cfg) {
    return cfg->has_saved && input->fd >= 0 && strcmp(input->mac, cfg->saved_mac) == 0;
}

int rc_dev_entries(const rc_view_state *st, int found_count, rc_dev_entry out[RC_DEV_ENTRIES]) {
    int n = 0;
    if (st->cfg->has_saved && !connected_to_saved(st->input, st->cfg))
        out[n++] = (rc_dev_entry){RC_DEV_SAVED, -1};
    out[n++] = (rc_dev_entry){RC_DEV_SCAN, -1};
    for (int i = 0; i < found_count && i < RC_MAX_DEVICES; ++i)
        out[n++] = (rc_dev_entry){RC_DEV_FOUND, i};
    if (st->input->fd >= 0) out[n++] = (rc_dev_entry){RC_DEV_DISCONNECT, -1};
    if (st->cfg->has_saved) out[n++] = (rc_dev_entry){RC_DEV_FORGET, -1};
    return n;
}

void rc_view_devices(tg_ui *ui, const rc_view_state *st, const rc_ble_device *found,
                     int found_count, bool scanned, int selected) {
    enum { W = 1200, X = (TG_UI_W - W) / 2, Y = 150, H = 780, PAGE = 6, ROW = 92, FIRST = Y + 150 };
    const rc_config *cfg = st->cfg;
    rc_dev_entry entries[RC_DEV_ENTRIES];
    int n = rc_dev_entries(st, found_count, entries);

    backdrop(ui);
    tg_ui_rect(ui, X, Y, W, H, 24, panel);
    tg_ui_outline(ui, X, Y, W, H, 24, 2, line);
    tg_ui_text(ui, TG_FONT_STRONG, X + 40, Y + 32, "Bluetooth devices", white);
    char sub[96];
    if (!scanned) snprintf(sub, sizeof sub, "Choose Scan to look for controllers");
    else if (found_count > 0)
        snprintf(sub, sizeof sub, "Found %d controller%s, strongest signal first",
                 found_count, found_count == 1 ? "" : "s");
    else snprintf(sub, sizeof sub, "None found. Turn on the ELRS BLE Joystick and scan again.");
    tg_ui_text(ui, TG_FONT_SMALL, X + 40, Y + 86, sub, muted);

    int start = selected / PAGE * PAGE;
    for (int i = start; i < n && i < start + PAGE; ++i) {
        int y = FIRST + (i - start) * ROW;
        const char *label = "";
        char detail[96] = "", value[24] = "";
        switch (entries[i].kind) {
        case RC_DEV_SAVED:
            label = "Connect saved controller";
            snprintf(detail, sizeof detail, "%s  [%s]",
                     cfg->saved_name[0] ? cfg->saved_name : "Controller", cfg->saved_mac);
            break;
        case RC_DEV_SCAN:
            label = scanned ? "Scan again" : "Scan";
            snprintf(detail, sizeof detail, "Look for nearby BLE HID / ELRS controllers");
            break;
        case RC_DEV_FOUND: {
            const rc_ble_device *d = &found[entries[i].found];
            bool is_live = st->input->fd >= 0 && strcmp(d->mac_str, st->input->mac) == 0;
            bool is_saved = cfg->has_saved && strcmp(d->mac_str, cfg->saved_mac) == 0;
            label = d->name;
            snprintf(detail, sizeof detail, "%s%s", d->mac_str,
                     is_live ? "   [Connected]" : is_saved ? "   [Saved]" : "");
            snprintf(value, sizeof value, "%d dBm", (int)d->rssi);
            break;
        }
        case RC_DEV_DISCONNECT:
            label = "Disconnect controller";
            snprintf(detail, sizeof detail, "%s", st->input->name);
            break;
        case RC_DEV_FORGET:
            label = "Forget saved controller";
            snprintf(detail, sizeof detail, "%s", cfg->saved_mac);
            break;
        }
        if (i == selected) {
            tg_ui_rect(ui, X + 24, y - 8, W - 48, ROW - 10, 14, row_bg);
            focus_ring(ui, X + 24, y - 8, W - 48, ROW - 10, 14, false);
        }
        tg_ui_text(ui, TG_FONT_BODY, X + 50, y, label, white);
        tg_ui_text(ui, TG_FONT_SMALL, X + 50, y + 40, detail, muted);
        if (value[0]) text_right(ui, TG_FONT_SMALL, X + W - 50, y + 8, value, i == selected ? accent : muted);
    }
    if (n > PAGE) {
        char page[32];
        snprintf(page, sizeof page, "%d / %d", start / PAGE + 1, (n + PAGE - 1) / PAGE);
        text_right(ui, TG_FONT_SMALL, X + W - 40, Y + 40, page, muted);
    }
    tg_ui_text(ui, TG_FONT_SMALL, X + 40, Y + H - 56, "Up/Down: move    OK: choose    Back: close", dim_text);
}

void rc_view_fw_menu(tg_ui *ui, const rc_view_state *st, const rc_stock_fw_info *stock,
                     int selected) {
    enum { W = 1200, X = (TG_UI_W - W) / 2, Y = 260, H = 460, ROW = 104, FIRST = Y + 150 };
    backdrop(ui);
    tg_ui_rect(ui, X, Y, W, H, 24, panel);
    tg_ui_outline(ui, X, Y, W, H, 24, 2, line);
    tg_ui_text(ui, TG_FONT_STRONG, X + 40, Y + 32, "Radio firmware (nRF52810)", white);
    char sub[128];
    snprintf(sub, sizeof sub, "Current: %s   |   Local stock backup: v%s (%u B)",
             st->fw_state == RC_FW_OK && st->fw_version && st->fw_version[0] ? st->fw_version
             : (st->fw_state == RC_FW_STOCK ? "Stock fw" :
                st->fw_state == RC_FW_UNVERIFIED ? "Unverified" : "DFU / None"),
             stock->version[0] ? stock->version : "unknown", stock->raw_size);
    tg_ui_text(ui, TG_FONT_SMALL, X + 40, Y + 86, sub, muted);

    bool have = st->fw_state == RC_FW_OK;
    const char *labels[2] = {
        "Restore stock DJI radio firmware",
        have ? "Update / reinstall RC Bridge firmware" : "Install RC Bridge firmware",
    };
    char detail0[128];
    snprintf(detail0, sizeof detail0,
             "Flash verified on-device stock v%s to re-enable DJI RC3 / Motion 3 (~40-60s)",
             stock->version[0] ? stock->version : "stock");
    const char *details[2] = {
        detail0,
        "Flash custom " RC_PROBE_REPLY " firmware for BLE / USB HID controllers (~15-30s)",
    };
    const char *tags[2] = {
        stock->from_cache ? "Cache" : "System",
        have ? RC_PROBE_REPLY : "Install",
    };

    for (int i = 0; i < 2; ++i) {
        int y = FIRST + i * ROW;
        if (i == selected) {
            tg_ui_rect(ui, X + 24, y - 8, W - 48, ROW - 12, 14, row_bg);
            focus_ring(ui, X + 24, y - 8, W - 48, ROW - 12, 14, false);
        }
        tg_ui_text(ui, TG_FONT_BODY, X + 50, y, labels[i], white);
        tg_ui_text(ui, TG_FONT_SMALL, X + 50, y + 40, details[i], muted);
        text_right(ui, TG_FONT_SMALL, X + W - 50, y + 8, tags[i], i == selected ? accent : muted);
    }
    tg_ui_text(ui, TG_FONT_SMALL, X + 40, Y + H - 56, "Up/Down: move    OK: choose    Back: close", dim_text);
}

typedef struct {
    const char *heading;
    const char *body;
} rc_help_item;

typedef struct {
    const char *tab;
    const char *title;
    rc_help_item items[4];
    int count;
} rc_help_page;

void rc_view_help(tg_ui *ui, int page) {
    static const rc_help_page pages[RC_HELP_PAGES] = {
        {
            .tab = "1. Start",
            .title = "Quick Start - First-Time Setup",
            .count = 4,
            .items = {
                {"1. Install RC firmware & cold-reboot goggles (one-time)",
                 "Select Firmware. Keep power on during transfer. Power-cycle goggles and reopen RC Bridge to verify " RC_PROBE_REPLY "."},
#ifdef RC_N3_CUSTOM
                {"2. Connect your radio over USB",
                 "Select USB mode and connect your radio with a USB data cable. Choose Joystick on the radio."},
#else
                {"2. Connect your radio (BLE or USB)",
                 "Pick Mode (BLE or USB), then open Controller to scan/connect your EdgeTX / ELRS radio."},
#endif
                {"3. Verify sticks & map channels (remove props first!)",
                 "Move sticks and switches to check the Mode 2 pads and CH1-13 bars. Press Down to learn inputs or flip directions."},
#ifdef RC_N3_CUSTOM
                {"4. Experimental N3 bench test only",
                 "Keep the aircraft off. Confirm the firmware and controller inputs. Link loss behavior is untested."},
#else
                {"4. Enable RC takeover & fly",
                 "Switch RC takeover to ON, then press Back to return to live view - rc_relay keeps running in the background."},
#endif
            },
        },
        {
            .tab = "2. BLE & USB",
            .title = "Connecting Your Radio (BLE & USB OTG)",
            .count = 4,
            .items = {
#ifdef RC_N3_CUSTOM
                {"Bluetooth LE unavailable on the tested N3",
                 "The N3 lacks the G3 Bluetooth drivers. Use a USB joystick for bench testing."},
                {"USB OTG (wired)",
#else
                {"Bluetooth LE (wireless, ~20 ms latency)",
                 "On EdgeTX / OpenTX open SYS -> ExpressLRS -> BLE Joystick and turn it ON. Set Mode = BLE, Bluetooth = ON, then Controller -> Scan."},
                {"USB OTG (wired, ~14.5 ms - matches stock RC3)",
#endif
                 "Set Mode = USB (Bluetooth turns off automatically) and plug your radio into the goggles' USB-C port with a data cable."},
                {"USB not detected? Fix goggles USB / OTG setting first!",
                 "Power off, hold BACK while powering on to boot stock UI (skip TinkerGlass), open goggles USB settings and turn OTG OFF, then reboot."},
                {"Recommended EdgeTX USB setting & saved profiles",
                 "Set EdgeTX default USB Mode to Joystick (not Ask) for ~1s cable-bump reconnect. Mappings save separately per BLE/USB radio."},
            },
        },
        {
            .tab = "3. O4 / SBUS",
            .title = "Channel Mapping & O4 / O3 Air Units (Betaflight)",
            .count = 4,
            .items = {
                {"Automatic aircraft protocol detection",
                 "O4 / O4 Pro / O3 Air Units auto-select SBUS Mode 4 (987..1500..2012 us). Avata 2 and Neo auto-select native RC3 Mode 3."},
                {"How to bind & flip channels",
                 "Press Down from the switch row to enter CH1-13 + Dial / Pause / Record. Left/Right selects Input (OK to learn) or Direction (OK to flip)."},
                {"O4 / Betaflight channels & head tracking",
                 "CH1-4 are AETR sticks and CH5-13 map to SBUS AUX1-9 (arm, modes, beeper). Goggles head tracking uses CH14-16 with no conflict."},
                {"Bench safety & failsafe",
#ifdef RC_N3_CUSTOM
                 "N3 link loss behavior is untested. Do not rely on flight controller failsafe or automatic RTH."},
#else
                 "Always remove propellers before testing arming or switches. Disconnecting the radio stops output at once to trigger FC failsafe / RTH."},
#endif
            },
        },
        {
            .tab = "4. Avata / RC3",
            .title = "RC3 Exclusive Channels (Avata 2 / Neo)",
            .count = 4,
            .items = {
                {"Must bind first - matches native DJI FPV RC3 controls",
                 "RC3-specific channels stay inactive until mapped to your radio. Press patterns (short press, double-press, long-hold) match stock RC3."},
                {"CH5 (Flight Mode) & CH6 (Start / Stop motors)",
                 "Map CH5 to a 3-pos switch for N / S / M mode. Map CH6 to a momentary button: in M mode, DOUBLE-PRESS to arm or stop motors."},
                {"Pause / RTH & Record (momentary buttons)",
                 "Pause / RTH: SHORT PRESS for emergency brake/hover, LONG HOLD (2s) for RTH. Record: each SHORT PRESS toggles video recording on/off."},
                {"Dial (Gimbal), CH10 (C1) & CH11 (Right 3-pos)",
                 "Map Dial to a wheel/slider for smooth gimbal tilt (unmapped stays centered). CH10 = C1 short press; CH11 = right 3-pos switch."},
            },
        },
        {
            .tab = "5. Restore",
            .title = "Restoring Stock Remotes & Troubleshooting",
            .count = 4,
            .items = {
#ifdef RC_N3_CUSTOM
                {"N3 stock backup",
                 "Firmware checks your backup of DJI radio 48.00.07.47. Custom firmware disables stock remotes."},
                {"Attempt a stock restore",
                 "Turn takeover off and choose Firmware. Confirm the backup check and Restore. Keep the aircraft off."},
                {"After transfer",
                 "Power-cycle the goggles and reopen RC Bridge to verify the running version. Check the log if verification fails."},
                {"Experimental N3 build",
                 "A tester restored stock firmware on one N3. A silent radio may need hardware repair."},
#else
                {"In-app stock restore (no PC, keeps TinkerGlass)",
                 "Turn takeover OFF. Choose Firmware -> Restore stock DJI radio firmware. Power-cycle and reopen RC Bridge to verify."},
                {"Fallback restore via DJI Assistant 2 (PC)",
                 "Power off, hold BACK while powering on to enter stock USB mode, then connect to a PC and click Refresh in DJI Assistant 2."},
                {"DFU / None after flash, or Betaflight sticks not moving",
                 "Cold power-cycle goggles after any radio flash. For Betaflight, verify RC takeover = ON, badge says Sending O4/O3, and SBUS UART is set."},
                {"Hardware safety lock (Goggles 3 zv902 only)",
                 "To prevent bricking untested models, custom radio flashing and in-app stock restore are strictly locked to verified Goggles 3 (zv902)."},
#endif
            },
        },
    };

    if (page < 0) page = 0;
    if (page >= RC_HELP_PAGES) page = RC_HELP_PAGES - 1;
    const rc_help_page *p = &pages[page];

    enum { W = 1200, X = (TG_UI_W - W) / 2, Y = 90, H = 900, PAD = 40 };
    backdrop(ui);
    tg_ui_rect(ui, X, Y, W, H, 24, panel);
    tg_ui_outline(ui, X, Y, W, H, 24, 2, line);

    tg_ui_text(ui, TG_FONT_STRONG, X + PAD, Y + 26, p->title, white);
    char pnum[24];
    snprintf(pnum, sizeof pnum, "Page %d / %d", page + 1, RC_HELP_PAGES);
    text_right(ui, TG_FONT_SMALL, X + W - PAD, Y + 32, pnum, accent);

    /* Top page tabs. */
    int tab_gap = 10;
    int tab_w = (W - 2 * PAD - (RC_HELP_PAGES - 1) * tab_gap) / RC_HELP_PAGES;
    int tab_y = Y + 82;
    int tab_h = 46;
    for (int i = 0; i < RC_HELP_PAGES; ++i) {
        int tx = X + PAD + i * (tab_w + tab_gap);
        bool active = i == page;
        tg_ui_rect(ui, tx, tab_y, tab_w, tab_h, 10, active ? row_bg : well);
        tg_ui_outline(ui, tx, tab_y, tab_w, tab_h, 10, active ? 2 : 1, active ? accent : line);
        int tw = tg_ui_text_width(ui, TG_FONT_SMALL, pages[i].tab);
        int th = tg_ui_line_height(ui, TG_FONT_SMALL);
        tg_ui_text(ui, TG_FONT_SMALL, tx + (tab_w - tw) / 2, tab_y + (tab_h - th) / 2,
                   pages[i].tab, active ? accent : muted);
    }

    tg_ui_rect(ui, X + PAD, tab_y + tab_h + 14, W - 2 * PAD, 2, 0, line);

    int y = tab_y + tab_h + 30;
    int body_w = W - 2 * PAD - 28;
    int h_heading = tg_ui_line_height(ui, TG_FONT_SMALL);
    for (int i = 0; i < p->count; ++i) {
        int h_body = text_wrap(ui, TG_FONT_SMALL, 0, 0, body_w, p->items[i].body, 0);
        int box_h = 12 + h_heading + 4 + h_body + 12;
        tg_ui_rect(ui, X + PAD, y, W - 2 * PAD, box_h, 12, row_bg);
        tg_ui_text(ui, TG_FONT_SMALL, X + PAD + 14, y + 10, p->items[i].heading, accent);
        (void)text_wrap(ui, TG_FONT_SMALL, X + PAD + 14, y + 10 + h_heading + 4,
                        body_w, p->items[i].body, muted);
        y += box_h + 14;
    }

    tg_ui_text(ui, TG_FONT_SMALL, X + PAD, Y + H - 52,
               "Left/Right or Up/Down: switch page    OK: next page    Back: close", dim_text);
}
