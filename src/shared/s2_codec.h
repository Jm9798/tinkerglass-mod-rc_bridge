/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_S2_CODEC_H
#define RC_S2_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "channels.h"
#include "input.h"

/* DJI stick frame payload[9] mode marker ((payload[9] >> 2) & 7):
 *   RC_STICK_MODE_RC3 (0x0c, mode 3): DJI consumer drones (Avata 2 wa520, Neo wa521, etc.)
 *   RC_STICK_MODE_O4  (0x10, mode 4): Air units outputting SBUS (O4 za530_lite/pro, O3 wm1695) */
enum {
    RC_STICK_MODE_RC3 = 0x0c,
    RC_STICK_MODE_O4  = 0x10,
};

/* Map DJI pigeon_current_type string (e.g. "za530_lite", "wa520") to payload[9] mode byte. */
uint8_t rc_s2_mode_for_aircraft(const char *type_str);
/* Read /cali/sdr/nvram/pigeon_current_type. Returns true and updates *mode_out only when a
 * non-empty aircraft string is read; returns false (preserving *mode_out) on error or during
 * dji_sdrs_agent's brief O_TRUNC write window. */
bool rc_s2_detect_mode(uint8_t *mode_out, char *aircraft_out, size_t aircraft_sz);

/* Stock 0x01/0x02 stick payload. CH1-4 are continuous; CH5-13 are three-position.
 * Fails unless the controller is connected and the plan is RC_PLAN_OK. Missing AUX inputs are sent low. */
bool rc_s2_encode_mode(const rc_input *input, const rc_plan *plan, uint8_t stick_mode, uint8_t payload[13]);
bool rc_s2_encode(const rc_input *input, const rc_plan *plan, uint8_t payload[13]);

#endif
