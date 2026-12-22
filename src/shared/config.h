/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_CONFIG_H
#define RC_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Output order of the four sticks: CH1 Roll, CH2 Pitch, CH3 Throttle, CH4 Yaw (AETR). */
typedef enum { RC_ROLL, RC_PITCH, RC_THROTTLE, RC_YAW, RC_STICK_COUNT } rc_stick;

/*
 * Output channels:
 *   CH1-4   (0..3)   : sticks (Roll, Pitch, Throttle, Yaw)
 *   CH5-13  (4..12)  : 3-position AUX (O4 SBUS AUX 1-9; CH5=RC3 Mode, CH10=RC3 C1, CH11=RC3 Sw3)
 *   RC3-14  (13)     : RC3 Gimbal Dial (payload[7], 0x16..0x40..0x69)
 *   RC3-15  (14)     : RC3 Pause / RTH button (payload[12] bit 4)
 *   RC3-16  (15)     : RC3 Record / Photo button (payload[12] bit 0)
 */
enum {
    RC_OUT_AUX = RC_STICK_COUNT,
    RC_OUT_AUX_COUNT = 9,
    RC_OUT_SBUS = RC_OUT_AUX + RC_OUT_AUX_COUNT, /* 13: CH1-CH13 */
    RC_OUT_DIAL = RC_OUT_SBUS,                   /* 13: Gimbal Dial */
    RC_OUT_PAUSE,                                /* 14: Pause / RTH */
    RC_OUT_REC,                                  /* 15: Record / Photo */
    RC_OUT_CHANNELS,                             /* 16 total */
};

/* Input transport: Bluetooth LE HID or USB OTG HID (evdev). */
typedef enum { RC_TRANSPORT_BLE = 0, RC_TRANSPORT_USB = 1 } rc_transport;

enum { RC_PROFILE_MAX = 64 };

typedef struct {
    rc_transport input_mode;   /* User-selected transport: BLE (default) or USB. */
    bool has_saved;            /* Last controller connected by the user. */
    uint8_t saved_addr[6];     /* Little-endian, as in HCI. */
    uint8_t saved_type;        /* 1 = Public, 2 = Random. */
    char saved_mac[18];
    char saved_name[48];
    char active_profile[RC_PROFILE_MAX]; /* Controller profile key (e.g. "ble_...", "usb_..."). */
    int source[RC_OUT_CHANNELS];      /* Controller input per output channel, -1 none. */
    bool reversed[RC_OUT_CHANNELS];   /* Sticks: 2000..1000; AUX: HIGH and LOW swapped. */
    int tx_rate_hz;                   /* Send rate to the firmware: 100 (default) or 200. */
} rc_config;

void rc_config_defaults(rc_config *cfg);
bool rc_config_load(rc_config *cfg);
bool rc_config_save(const rc_config *cfg);
/* Build a filesystem-safe profile key for a controller (transport + MAC/VID:PID + name). */
void rc_profile_key(rc_transport transport, const char *mac, const char *name,
                    char *out, size_t size);
/* Switch cfg's channel mapping to the profile for this controller.
 * Loads profiles/<key>.txt if saved; inherits legacy config.txt on first upgrade;
 * otherwise resets channels to defaults. Returns true if active_profile changed. */
bool rc_config_select_profile(rc_config *cfg, rc_transport transport,
                              const char *mac, const char *name);

#endif
