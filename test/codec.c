/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "../src/shared/channels.h"
#include "../src/shared/s2_codec.h"

#include <assert.h>
#include <stdio.h>

static unsigned stick(const uint8_t frame[13], unsigned index) {
    unsigned bit = 11 * index, byte = 1 + bit / 8, shift = bit % 8;
    return ((unsigned)frame[byte] | ((unsigned)frame[byte + 1] << 8) |
            ((unsigned)frame[byte + 2] << 16)) >> shift & 0x7ff;
}

static bool encode(const rc_input *in, const rc_config *cfg, rc_plan *plan, uint8_t frame[13]) {
    rc_plan_build(plan, in, cfg);
    return rc_s2_encode(in, plan, frame);
}

int main(void) {
    static rc_input in = {.status = RC_CONNECTED, .count = 16};
    rc_config cfg = {0};
    rc_plan plan;
    uint8_t frame[13];
    rc_mapping_reset(&cfg);
    for (unsigned i = 0; i < 16; ++i)
        in.channels[i] = (rc_channel){.min = 0, .max = 2000, .value = 1000};
    in.channels[0].value = 0;
    in.channels[1].value = 2000;
    in.channels[4].value = 0;
    in.channels[5].value = 1000;
    in.channels[6].value = 2000;

    /* Default: CH1-13 from inputs 1-13, DJI RC3 stick range 364..1024..1684. */
    assert(encode(&in, &cfg, &plan, frame) && plan.status == RC_PLAN_OK);
    assert(stick(frame, 0) == 364);    /* 1000 us */
    assert(stick(frame, 1) == 1684);   /* 2000 us */
    assert(stick(frame, 2) == 1024);   /* 1500 us */
    assert(stick(frame, 3) == 1024);
    assert(frame[7] == RC_DIAL_MID);   /* RC3 Gimbal Dial center (0x40) when unmapped */
    assert(frame[9] == RC_STICK_MODE_RC3);
    assert(frame[10] == 0x56 && frame[11] == 0x55 && frame[12] == 0);
    assert(plan.output_of[4] == 4 && plan.output_of[12] == 12 && plan.output_of[13] == -1);

    /* Auto aircraft mode mapping: O4/O3 air units -> 0x10 (mode 4), consumer drones -> 0x0c (mode 3). */
    assert(rc_s2_mode_for_aircraft("za530_lite") == RC_STICK_MODE_O4);
    assert(rc_s2_mode_for_aircraft("za530_pro\n") == RC_STICK_MODE_O4);
    assert(rc_s2_mode_for_aircraft("wm1695") == RC_STICK_MODE_O4);
    assert(rc_s2_mode_for_aircraft("wa520") == RC_STICK_MODE_RC3);
    assert(rc_s2_mode_for_aircraft("wa521") == RC_STICK_MODE_RC3);
    assert(rc_s2_mode_for_aircraft("") == RC_STICK_MODE_RC3);
    assert(rc_s2_encode_mode(&in, &plan, RC_STICK_MODE_O4, frame) && frame[9] == 0x10);
    /* O4/O3 SBUS mode uses symmetric CRSF/SBUS 11-bit stick range 172..992..1812 (987..1500..2012 us). */
    assert(stick(frame, 0) == 172);    /* 987 us */
    assert(stick(frame, 1) == 1812);   /* 2012 us */
    assert(stick(frame, 2) == 992);    /* 1500 us */
    assert(stick(frame, 3) == 992);
    assert(rc_stick_us_sbus(&in.channels[0], false) == 987);
    assert(rc_stick_us_sbus(&in.channels[1], false) == 2012);
    assert(rc_stick_us_sbus(&in.channels[2], false) == 1500);
    assert(rc_s2_encode_mode(&in, &plan, RC_STICK_MODE_RC3, frame) && frame[9] == 0x0c);
    assert(stick(frame, 0) == 364 && stick(frame, 1) == 1684 && stick(frame, 2) == 1024);
    /* Missing/unreadable pigeon_current_type must preserve caller's previous mode. */
    uint8_t kept = RC_STICK_MODE_O4;
    assert(!rc_s2_detect_mode(&kept, NULL, 0) && kept == RC_STICK_MODE_O4);

    /* RC3 extras: Gimbal Dial (payload[7]), Pause/RTH (payload[12] bit 4), Rec (bit 0). */
    rc_mapping_assign(&cfg, RC_OUT_DIAL, 13);
    rc_mapping_assign(&cfg, RC_OUT_PAUSE, 14);
    rc_mapping_assign(&cfg, RC_OUT_REC, 15);
    in.channels[13].value = 1000; /* mid -> 0x40 */
    in.channels[14].value = 2000; /* HIGH -> Pause pressed (0x10) */
    in.channels[15].value = 2000; /* HIGH -> Rec pressed (0x01) */
    assert(encode(&in, &cfg, &plan, frame));
    assert(frame[7] == 0x40 && frame[12] == 0x11);
    in.channels[13].value = 2000; /* max -> 0x69 */
    assert(encode(&in, &cfg, &plan, frame) && frame[7] == 0x69);
    in.channels[13].value = 0;    /* min -> 0x16 */
    assert(encode(&in, &cfg, &plan, frame) && frame[7] == 0x16);
    cfg.reversed[RC_OUT_DIAL] = true;
    assert(encode(&in, &cfg, &plan, frame) && frame[7] == 0x69);
    rc_mapping_reset(&cfg);
    assert(cfg.source[RC_OUT_DIAL] == -1 && cfg.source[RC_OUT_PAUSE] == -1 && cfg.source[RC_OUT_REC] == -1);
    assert(rc_stick_us(&in.channels[0], false) == 1000 && rc_stick_us(&in.channels[0], true) == 2000);
    assert(rc_stick_us(&in.channels[2], false) == 1500);
    /* ELRS joystick: axis 16384 of 0..32767 is the radio's 1500 us (DJI 1024 / SBUS 992). */
    rc_channel axis = {.min = 0, .max = 32767, .value = 16384};
    assert(rc_stick_raw(&axis, false) == 1024 && rc_stick_us(&axis, false) == 1500);
    assert(rc_stick_raw_sbus(&axis, false) == 992 && rc_stick_raw_sbus(&axis, true) == 992);
    axis = (rc_channel){.min = -32768, .max = 32767, .value = 0};   /* signed builds */
    assert(rc_stick_raw(&axis, false) == 1024 && rc_stick_raw_sbus(&axis, false) == 992);
    assert(rc_stick_raw_sbus(&axis, true) == 992 && rc_stick_us_sbus(&axis, true) == 1500);
    axis = (rc_channel){.min = 0, .max = 32767, .value = 0};
    assert(rc_stick_raw_sbus(&axis, false) == 172 && rc_stick_raw_sbus(&axis, true) == 1812);

    cfg.reversed[RC_ROLL] = true;
    assert(encode(&in, &cfg, &plan, frame) && stick(frame, 0) == 1684);
    cfg.reversed[RC_ROLL] = false;
    /* A reversed AUX swaps HIGH and LOW (CH7: input 7 is HIGH). */
    cfg.reversed[6] = true;
    assert(encode(&in, &cfg, &plan, frame) && (frame[10] & 3) == 0);
    cfg.reversed[6] = false;

    /* Assigning an input that CH5 used swaps the two channels. */
    rc_mapping_assign(&cfg, RC_YAW, 4);
    assert(cfg.source[RC_YAW] == 4 && cfg.source[4] == 3);
    assert(encode(&in, &cfg, &plan, frame));
    assert(stick(frame, 3) == 364 && (frame[12] >> 2 & 3) == 1);
    /* An AUX can take an input beyond CH13; the swapped-out one is no longer sent. */
    rc_mapping_assign(&cfg, 12, 15);
    assert(cfg.source[12] == 15 && plan.output_of[12] == 12);
    rc_plan_build(&plan, &in, &cfg);
    assert(plan.output_of[12] == -1 && plan.output_of[15] == 12);
    rc_mapping_reset(&cfg);

    /* Duplicates from a hand-edited file are dropped; a stick without input blocks sending. */
    cfg.source[RC_PITCH] = 0;
    rc_plan_build(&plan, &in, &cfg);
    assert(plan.status == RC_PLAN_CONFLICT && plan.conflict[0] == RC_ROLL && plan.conflict[1] == RC_PITCH);
    rc_mapping_normalize(&cfg);
    assert(cfg.source[RC_PITCH] == -1);
    assert(!encode(&in, &cfg, &plan, frame) && plan.status == RC_PLAN_MISSING_AXIS && plan.missing == RC_PITCH);
    rc_mapping_reset(&cfg);

    in.status = RC_WAITING;
    assert(!encode(&in, &cfg, &plan, frame));
    in.status = RC_CONNECTED;

    in.count = 4;
    assert(encode(&in, &cfg, &plan, frame));
    assert(frame[10] == 0 && frame[11] == 0 && frame[12] == 0);
    in.count = 3;
    assert(!encode(&in, &cfg, &plan, frame) && plan.missing == RC_YAW);
    in.count = 16;

    /* Learning picks the input that moved most, with its direction. */
    int base[RC_MAX_CHANNELS] = {0};
    bool decreased = false;
    in.channels[8].button = true;
    in.channels[8].max = 1;
    in.channels[8].value = 0;
    for (unsigned i = 0; i < 16; ++i) base[i] = in.channels[i].value;
    assert(rc_learn_detect(&in, base, true, &decreased) == -1);
    in.channels[2].value = 1400;                  /* small move: ignored */
    assert(rc_learn_detect(&in, base, true, &decreased) == -1);
    in.channels[3].value = 200;                   /* -40 % */
    assert(rc_learn_detect(&in, base, true, &decreased) == 3 && decreased);
    in.channels[8].value = 1;                     /* button: only for AUX */
    assert(rc_learn_detect(&in, base, true, &decreased) == 3);
    assert(rc_learn_detect(&in, base, false, &decreased) == 8 && !decreased);
    puts("RC 13-channel codec OK");
    return 0;
}
