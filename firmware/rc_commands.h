/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_COMMANDS_H
#define RC_COMMANDS_H

#define RC_CMD_SET       0x40u
#define RC_CID_STICK     0x01u
#define RC_CID_KEEPALIVE 0x02u
#define RC_CID_PROBE     0x03u
#define RC_CID_SIGNAL    0x04u
#define RC_PROBE_PREFIX  "RCBR/"
#ifdef RC_N3_CUSTOM
/* Distinguish the N3 image on both the private link and the 0x69
 * management channel. Only the exact private reply authorizes sticks. */
#define RC_PROBE_REPLY   "RCBR/2.5-N3"
#define RC_VER_B0        0x03u
#else
#define RC_PROBE_REPLY   "RCBR/2.5"
/* Custom 0x69 cmd_id=1 version (01.00.00.01, strictly below stock 48.00.00.84)
 * so DJI Assistant 2 recognizes module 1403 as alive and eligible for Refresh. */
#define RC_VER_B0        0x01u
#endif
#define RC_VER_B1        0x00u
#define RC_VER_B2        0x00u
#define RC_VER_B3        0x01u
#define RC_DUSS_ID(set, id) (((uint32_t)(set) << 16) | (id))
#define RC_CID_REFLASH   0xFEu

#endif
