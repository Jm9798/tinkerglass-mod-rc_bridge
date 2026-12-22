/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_CHANNELS_H
#define RC_CHANNELS_H

#include <stddef.h>

#include "config.h"
#include "input.h"

/* ---- the mapping (pure, shared by config, UI and tests) ---------------- */

const char *rc_stick_name(rc_stick stick);
/* "Roll" ... "Yaw" for CH1-4, "AUX 1 (Mode)" ... for CH5-13, and RC3 extras for 14-16. */
const char *rc_output_name(int output);
/* Short row tag: "CH1".."CH13", or "RC3" for RC3-specific controls (Dial/Pause/Rec). */
const char *rc_output_tag(int output);
/* Default: CH1-13 take controller inputs 1-13; RC3 extras default to unmapped (-1). */
void rc_mapping_reset(rc_config *cfg);
/* Give `input` to `output`; a channel already using it takes `output`'s previous input. */
void rc_mapping_assign(rc_config *cfg, int output, int input);
/* Drop duplicates left by hand-edited files. */
void rc_mapping_normalize(rc_config *cfg);

/* ---- the plan for the current controller -------------------------------- */

typedef enum {
    RC_PLAN_OK,
    RC_PLAN_NO_INPUT,       /* No controller data. */
    RC_PLAN_CONFLICT,       /* Two sticks use the same input. */
    RC_PLAN_MISSING_AXIS,   /* A stick has no input this controller reports. */
} rc_plan_status;

typedef struct {
    rc_plan_status status;
    rc_stick conflict[2];               /* Valid for RC_PLAN_CONFLICT. */
    rc_stick missing;                   /* Valid for RC_PLAN_MISSING_AXIS. */
    int source[RC_OUT_CHANNELS];        /* Input index per output channel, -1 none. */
    bool inverted[RC_OUT_CHANNELS];
    int output_of[RC_MAX_CHANNELS];     /* First output channel per input, -1 not sent. */
} rc_plan;

void rc_plan_build(rc_plan *plan, const rc_input *input, const rc_config *cfg);
/* One line for the UI, empty for RC_PLAN_OK. */
void rc_plan_problem(const rc_plan *plan, char *out, size_t size);
/*
 * Sticks: map controller HID axes onto the target aircraft's native 11-bit stick range:
 * - DJI consumer drones (Avata 2, Neo; payload[9] = 0x0c):
 *   364 (min / 1000 us) .. 1024 (center / 1500 us) .. 1684 (max / 2000 us).
 * - O4 / O4 Pro / O3 Air Units outputting SBUS (payload[9] = 0x10):
 *   172 (987 us) .. 992 (1500 us) .. 1812 (2012 us), symmetric around 992 (±820)
 *   so both normal and reversed sticks hit exact 1500 us in Betaflight (880 + raw * 5 / 8).
 */
enum { RC_DJI_MIN = 364, RC_DJI_MID = 1024, RC_DJI_MAX = 1684 };
enum { RC_CRSF_MIN = 172, RC_CRSF_MID = 992, RC_CRSF_MAX = 1812 };
int rc_stick_raw(const rc_channel *channel, bool inverted);
int rc_stick_raw_sbus(const rc_channel *channel, bool inverted);
/* Microseconds for UI display: 1000..2000 (DJI) or 987..2012 (O4 SBUS). */
int rc_stick_us(const rc_channel *channel, bool inverted);
int rc_stick_us_sbus(const rc_channel *channel, bool inverted);
/* AUX: 0 low / 1 mid / 2 high. */
int rc_aux_level(const rc_channel *channel, bool reversed);
/* RC3 Gimbal Dial (payload[7]): 0x16 down .. 0x40 center .. 0x69 up. */
enum { RC_DIAL_MIN = 0x16, RC_DIAL_MID = 0x40, RC_DIAL_MAX = 0x69 };
int rc_dial_raw(const rc_channel *channel, bool reversed);
/* RC3 momentary button (Pause/RTH, Record): true when pressed / HIGH. */
bool rc_button_active(const rc_channel *channel, bool reversed);

/* ---- learning ------------------------------------------------------------- */

/* The input that moved furthest from `baseline` (at least 30 % of its range, or any button
 * change), -1 if none yet. Sticks only consider proportional inputs; *decreased tells which
 * way it moved (for logs: learning never changes a channel's direction). */
int rc_learn_detect(const rc_input *input, const int baseline[RC_MAX_CHANNELS],
                    bool sticks_only, bool *decreased);

#endif
