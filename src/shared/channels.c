/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "channels.h"

#include <stdint.h>
#include <stdio.h>

const char *rc_stick_name(rc_stick stick) {
    static const char *const names[RC_STICK_COUNT] = {"Roll", "Pitch", "Throttle", "Yaw"};
    return stick < RC_STICK_COUNT ? names[stick] : "?";
}

const char *rc_output_name(int output) {
    static const char *const names[RC_OUT_CHANNELS - RC_OUT_AUX] = {
        "AUX1 (Mode)", "AUX2 (Start)", "AUX3", "AUX4", "AUX5",
        "AUX6 (C1)", "AUX7 (Cam3)", "AUX8", "AUX9",
        "Gimbal Dial", "Pause / RTH", "Rec / Photo",
    };
    if (output >= 0 && output < RC_OUT_AUX) return rc_stick_name((rc_stick)output);
    if (output >= RC_OUT_AUX && output < RC_OUT_CHANNELS) return names[output - RC_OUT_AUX];
    return "?";
}

const char *rc_output_tag(int output) {
    static const char *const tags[RC_OUT_CHANNELS] = {
        "CH1", "CH2", "CH3", "CH4", "CH5", "CH6", "CH7", "CH8",
        "CH9", "CH10", "CH11", "CH12", "CH13", "RC3", "RC3", "RC3",
    };
    return (output >= 0 && output < RC_OUT_CHANNELS) ? tags[output] : "?";
}

void rc_mapping_reset(rc_config *cfg) {
    for (int o = 0; o < RC_OUT_CHANNELS; ++o)
        cfg->source[o] = o < RC_OUT_SBUS ? o : -1;
    for (int o = 0; o < RC_OUT_CHANNELS; ++o) cfg->reversed[o] = false;
}

void rc_mapping_assign(rc_config *cfg, int output, int input) {
    if (output < 0 || output >= RC_OUT_CHANNELS) return;
    int previous = cfg->source[output];
    if (input >= 0)
        for (int o = 0; o < RC_OUT_CHANNELS; ++o)
            if (o != output && cfg->source[o] == input) cfg->source[o] = previous;
    cfg->source[output] = input;
}

void rc_mapping_normalize(rc_config *cfg) {
    for (int o = 0; o < RC_OUT_CHANNELS; ++o)
        for (int p = 0; p < o; ++p)
            if (cfg->source[o] >= 0 && cfg->source[o] == cfg->source[p]) cfg->source[o] = -1;
}

void rc_plan_build(rc_plan *plan, const rc_input *input, const rc_config *cfg) {
    plan->status = RC_PLAN_OK;
    for (int i = 0; i < RC_MAX_CHANNELS; ++i) plan->output_of[i] = -1;
    for (int o = 0; o < RC_OUT_CHANNELS; ++o) plan->source[o] = cfg->source[o];
    for (int o = 0; o < RC_OUT_CHANNELS; ++o) plan->inverted[o] = cfg->reversed[o];

    for (int s = 0; s < RC_STICK_COUNT && plan->status == RC_PLAN_OK; ++s)
        for (int t = 0; t < s; ++t)
            if (plan->source[s] >= 0 && plan->source[s] == plan->source[t]) {
                plan->status = RC_PLAN_CONFLICT;
                plan->conflict[0] = (rc_stick)t;
                plan->conflict[1] = (rc_stick)s;
                break;
            }
    if (plan->status == RC_PLAN_OK && input->count == 0) plan->status = RC_PLAN_NO_INPUT;
    for (int s = 0; s < RC_STICK_COUNT && plan->status == RC_PLAN_OK; ++s)
        if (plan->source[s] < 0 || (unsigned)plan->source[s] >= input->count) {
            plan->status = RC_PLAN_MISSING_AXIS;
            plan->missing = (rc_stick)s;
        }
    for (int o = 0; o < RC_OUT_CHANNELS; ++o) {
        int src = plan->source[o];
        if (src >= 0 && (unsigned)src < input->count && plan->output_of[src] < 0)
            plan->output_of[src] = o;
    }
}

void rc_plan_problem(const rc_plan *plan, char *out, size_t size) {
    switch (plan->status) {
    case RC_PLAN_OK:
        snprintf(out, size, "%s", "");
        break;
    case RC_PLAN_NO_INPUT:
        snprintf(out, size, "No controller input");
        break;
    case RC_PLAN_CONFLICT:
        snprintf(out, size, "%s and %s use the same input",
                 rc_stick_name(plan->conflict[0]), rc_stick_name(plan->conflict[1]));
        break;
    case RC_PLAN_MISSING_AXIS:
        snprintf(out, size, "%s has no input. Select CH%d and press OK to learn.",
                 rc_stick_name(plan->missing), plan->missing + 1);
        break;
    }
}

static unsigned scaled(const rc_channel *ch, unsigned max) {
    if (ch->max <= ch->min) return 0;
    int value = ch->value;
    if (value < ch->min) value = ch->min;
    if (value > ch->max) value = ch->max;
    return (unsigned)(((uint64_t)(value - ch->min) * max + (unsigned)(ch->max - ch->min) / 2u) /
                      (unsigned)(ch->max - ch->min));
}

int rc_stick_raw(const rc_channel *channel, bool inverted) {
    unsigned span = RC_DJI_MAX - RC_DJI_MIN;
    unsigned v = scaled(channel, span);
    return RC_DJI_MIN + (int)(inverted ? span - v : v);
}

int rc_stick_raw_sbus(const rc_channel *channel, bool inverted) {
    unsigned span = RC_CRSF_MAX - RC_CRSF_MIN;
    unsigned v = scaled(channel, span);
    return RC_CRSF_MIN + (int)(inverted ? span - v : v);
}

int rc_stick_us(const rc_channel *channel, bool inverted) {
    int span = RC_DJI_MAX - RC_DJI_MIN;
    return 1000 + ((rc_stick_raw(channel, inverted) - RC_DJI_MIN) * 1000 + span / 2) / span;
}

int rc_stick_us_sbus(const rc_channel *channel, bool inverted) {
    return 880 + (rc_stick_raw_sbus(channel, inverted) * 5) / 8;
}

int rc_aux_level(const rc_channel *channel, bool reversed) {
    int level;
    if (channel->button) level = channel->value ? 2 : 0;
    else {
        unsigned value = scaled(channel, 3000);
        level = value < 1000 ? 0 : (value < 2000 ? 1 : 2);
    }
    return reversed ? 2 - level : level;
}

int rc_dial_raw(const rc_channel *channel, bool reversed) {
    unsigned span = RC_DIAL_MAX - RC_DIAL_MIN;
    unsigned v = scaled(channel, span);
    return RC_DIAL_MIN + (int)(reversed ? span - v : v);
}

bool rc_button_active(const rc_channel *channel, bool reversed) {
    return rc_aux_level(channel, reversed) == 2;
}

int rc_learn_detect(const rc_input *input, const int baseline[RC_MAX_CHANNELS],
                    bool sticks_only, bool *decreased) {
    enum { THRESHOLD = 300 };   /* per mille of the input's range */
    int best = -1;
    int64_t best_norm = 0;
    for (unsigned i = 0; i < input->count && i < RC_MAX_CHANNELS; ++i) {
        const rc_channel *ch = &input->channels[i];
        int64_t span = (int64_t)ch->max - ch->min;
        if (span <= 0 || (sticks_only && ch->button)) continue;
        int64_t delta = (int64_t)ch->value - baseline[i];
        int64_t norm = (delta < 0 ? -delta : delta) * 1000 / span;
        if (norm >= THRESHOLD && norm > best_norm) {
            best = (int)i;
            best_norm = norm;
            *decreased = delta < 0;
        }
    }
    return best;
}
