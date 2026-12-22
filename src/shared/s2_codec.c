/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "s2_codec.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

uint8_t rc_s2_mode_for_aircraft(const char *type_str) {
    if (!type_str) return RC_STICK_MODE_RC3;
    while (*type_str && isspace((unsigned char)*type_str)) ++type_str;
    /* Air units (O4 Lite/Pro = za530_lite/za530_pro, O3 = wm1695) require mode 4 (0x10)
     * for SBUS output; consumer drones (Avata 2 = wa520, Neo = wa521, etc.) use mode 3 (0x0c). */
    if (strncmp(type_str, "za530", 5) == 0 || strncmp(type_str, "wm1695", 6) == 0)
        return RC_STICK_MODE_O4;
    return RC_STICK_MODE_RC3;
}

bool rc_s2_detect_mode(uint8_t *mode_out, char *aircraft_out, size_t aircraft_sz) {
    int fd = open("/cali/sdr/nvram/pigeon_current_type", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    while (n > 0 && isspace((unsigned char)buf[n - 1])) buf[--n] = '\0';
    const char *p = buf;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (!*p) return false;
    if (aircraft_out && aircraft_sz) snprintf(aircraft_out, aircraft_sz, "%s", p);
    if (mode_out) *mode_out = rc_s2_mode_for_aircraft(p);
    return true;
}

bool rc_s2_encode_mode(const rc_input *input, const rc_plan *plan, uint8_t stick_mode, uint8_t payload[13]) {
    if (!input || !plan || !payload || input->status != RC_CONNECTED || plan->status != RC_PLAN_OK)
        return false;

    uint8_t mode = stick_mode ? stick_mode : RC_STICK_MODE_RC3;
    bool sbus_range = (mode == RC_STICK_MODE_O4);
    uint16_t value[RC_STICK_COUNT];
    for (unsigned i = 0; i < RC_STICK_COUNT; ++i) {
        const rc_channel *ch = &input->channels[plan->source[i]];
        value[i] = (uint16_t)(sbus_range ? rc_stick_raw_sbus(ch, plan->inverted[i])
                                         : rc_stick_raw(ch, plan->inverted[i]));
    }

    memset(payload, 0, 13);
    uint64_t bits = (uint64_t)value[RC_ROLL] | ((uint64_t)value[RC_PITCH] << 11) |
                    ((uint64_t)value[RC_THROTTLE] << 22) | ((uint64_t)value[RC_YAW] << 33);
    for (unsigned i = 0; i < 6; ++i) payload[1 + i] = (uint8_t)(bits >> (8 * i));
    payload[7] = RC_DIAL_MID; /* RC3 Gimbal Dial center (0x40) when unmapped. */
    int dial_src = plan->source[RC_OUT_DIAL];
    if (dial_src >= 0 && (unsigned)dial_src < input->count)
        payload[7] = (uint8_t)rc_dial_raw(&input->channels[dial_src], plan->inverted[RC_OUT_DIAL]);

    payload[9] = mode;

    uint8_t aux[RC_OUT_AUX_COUNT] = {0};
    for (unsigned i = 0; i < sizeof aux; ++i) {
        int src = plan->source[RC_OUT_AUX + i];
        if (src >= 0 && (unsigned)src < input->count) aux[i] = (uint8_t)rc_aux_level(&input->channels[src], plan->inverted[RC_OUT_AUX + i]);
    }
    uint8_t p12 = (uint8_t)(aux[0] << 2); /* CH5: RC3 Mode N/S/M (bits 3:2) */
    int pause_src = plan->source[RC_OUT_PAUSE];
    if (pause_src >= 0 && (unsigned)pause_src < input->count &&
        rc_button_active(&input->channels[pause_src], plan->inverted[RC_OUT_PAUSE]))
        p12 |= 0x10; /* RC3 Pause / RTH (bit 4) */
    int rec_src = plan->source[RC_OUT_REC];
    if (rec_src >= 0 && (unsigned)rec_src < input->count &&
        rc_button_active(&input->channels[rec_src], plan->inverted[RC_OUT_REC]))
        p12 |= 0x01; /* RC3 Record / Photo (bit 0) */
    payload[12] = p12;
    payload[10] = (uint8_t)((aux[1] << 6) | (aux[2] << 0) |
                            (aux[3] << 2) | (aux[4] << 4)); /* CH6-9 */
    payload[11] = (uint8_t)((aux[5] << 0) | (aux[6] << 2) |
                            (aux[7] << 4) | (aux[8] << 6)); /* CH10 (C1), CH11 (Cam3), CH12-13 */
    return true;
}

bool rc_s2_encode(const rc_input *input, const rc_plan *plan, uint8_t payload[13]) {
    return rc_s2_encode_mode(input, plan, RC_STICK_MODE_RC3, payload);
}
