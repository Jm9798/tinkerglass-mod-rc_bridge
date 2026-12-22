/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef RC_INPUT_H
#define RC_INPUT_H

#include <stdbool.h>
#include <stdint.h>

#include "config.h"

enum { RC_MAX_CHANNELS = 128, RC_MAX_DEVICES = 12 };

typedef struct {
    char label[16];
    int code, value, min, max;
    bool button;
} rc_channel;

typedef enum {
    RC_WAITING,
    RC_CONNECTED,
    RC_NO_ACCESS,
    RC_UNAVAILABLE,
} rc_status;

typedef struct {
    uint8_t addr[6];      /* Little-endian Bluetooth address as in HCI */
    uint8_t addr_type;    /* 1 = Public, 2 = Random */
    int8_t rssi;          /* Signal strength in dBm */
    char name[48];
    char mac_str[18];     /* "AA:BB:CC:DD:EE:FF" */
} rc_ble_device;

typedef struct {
    char path[64];        /* "/dev/input/eventX" */
    char name[64];
    unsigned axes;
    unsigned buttons;
} rc_usb_device;

/* Unified BLE HID or USB OTG HID (evdev) controller input. */
typedef struct {
    rc_transport transport;      /* RC_TRANSPORT_BLE or RC_TRANSPORT_USB */
    int fd;                      /* ATT socket (BLE) or evdev fd (USB), -1 when disconnected */
    int hci_fd;                  /* BLE only, -1 for USB */
    uint16_t ble_conn_handle;
    uint16_t ble_report_handle;
    rc_status status;
    char name[64];
    char mac[18];                /* BLE MAC or "USB" */
    char usb_path[64];           /* USB evdev path, e.g. "/dev/input/event4" */
    unsigned count;
    rc_channel channels[RC_MAX_CHANNELS];
    int64_t since_ms;            /* When this process took the link, for timing logs. */
    bool reported;               /* A report arrived since then. */
} rc_input;

void rc_close(rc_input *input);
/* Scan without touching an existing connection; returns the count sorted by RSSI, -1 if hci0 is unusable. */
int rc_ble_discover(rc_ble_device *out, int max_out, int duration_ms, rc_status *status_out);
bool rc_connect_device(rc_input *input, const uint8_t addr[6], uint8_t addr_type, const char *name);
/* An LE link the kernel holds on hci0, made by any process. */
typedef struct {
    uint16_t handle;
    char mac[18];
} rc_ble_link;
/* Current LE links (the system's view, not this process's): count, -1 without hci0. */
int rc_ble_links(rc_ble_link *out, int max);

/* Take over a connection another process set up (the relay and the UI hand it back and forth). */
void rc_adopt(rc_input *input, int att_fd, int hci_fd, uint16_t conn_handle, uint16_t report_handle,
              const char *name, const char *mac);
/* Close this process's copies of the sockets without disconnecting: another process holds the link. */
void rc_detach(rc_input *input);
/* Suppress per-attempt connection warnings (the relay's reconnect loop logs a summary). */
void rc_input_quiet(bool quiet);
/* True when channel values were refreshed or the controller disconnected (fd becomes -1). */
bool rc_update(rc_input *input, int timeout_ms);
/* Read current BLE connection RSSI (dBm) via HCI_Read_RSSI without touching input->hci_fd. */
bool rc_read_ble_rssi(const rc_input *input, int8_t *rssi_dbm);

/* ---- USB OTG HID (evdev) backend ---------------------------------------- */
/* Scan /dev/input/event* for USB joysticks (BUS_USB with >= 4 absolute axes). */
int rc_usb_discover(rc_usb_device *out, int max_out);
/* Open a specific USB evdev path (or first available if path == NULL). */
bool rc_usb_connect(rc_input *input, const char *path);
/* Adopt an already-open USB evdev fd handed between UI and rc_relay. */
bool rc_adopt_usb(rc_input *input, int fd, const char *name, const char *path);
/* Read pending evdev events; called by rc_update() when transport == RC_TRANSPORT_USB. */
bool rc_usb_update(rc_input *input, int timeout_ms);
/* Close USB fd (called by rc_close() / rc_detach()). */
void rc_usb_close(rc_input *input);

#endif
