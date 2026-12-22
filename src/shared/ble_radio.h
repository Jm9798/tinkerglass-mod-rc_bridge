/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_BLE_RADIO_H
#define RC_BLE_RADIO_H

#include <stdbool.h>

/* Bring up the goggles' local Bluetooth controller if stock boot left it off. */
bool rc_ble_radio_prepare(void);
void rc_ble_radio_stop(void);
/* The system's adapter: 0 no hci0, 1 present but down, 2 up, -1 cannot tell. Cheap (one ioctl). */
int rc_ble_radio_state(void);

#endif
