/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_RELAY_CLIENT_H
#define RC_RELAY_CLIENT_H

#include <stdbool.h>

#include "input.h"
#include "relay_proto.h"

/* The UI's side of the relay. fd is -1 while no relay runs. */
typedef struct {
    int fd;
} rc_relay_client;

/* Attach to a relay that is already running (the UI was reopened during takeover). */
bool rc_relay_attach(rc_relay_client *client);
/* Start rc_relay with the UI's connection; on success the UI's copies are released.
 * mode is RC_MODE_HOLD or RC_MODE_SEND. */
bool rc_relay_start(rc_relay_client *client, rc_input *input, const char *mode);
/* Latest values and counters; false once the relay has gone. */
bool rc_relay_query(rc_relay_client *client, rc_relay_status *status);
/* Stop the relay; the controller connection comes back into `input` when it still exists. */
bool rc_relay_stop(rc_relay_client *client, rc_input *input);
/* Forget the relay without stopping it (the UI is closing). */
void rc_relay_release(rc_relay_client *client);

#endif
