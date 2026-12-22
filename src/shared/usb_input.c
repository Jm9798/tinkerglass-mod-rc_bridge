/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * USB OTG HID (Linux evdev) controller backend.
 *
 * Scans /dev/input/event* for BUS_USB devices exposing at least 4 absolute axes
 * (EdgeTX / OpenTX / ELRS USB Joystick, gamepads), ignoring built-in goggles
 * platform keys and touchpads. Populates the same rc_input.channels[] layout as
 * the BLE HID backend so channel mapping, encoding, UI, and rc_relay stay unified.
 */
#include "input.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tgc.h"

#ifdef __linux__
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>

enum { USB_EVENT_SCAN_MAX = 32 };

#define BIT_WORD_BITS (8u * sizeof(unsigned long))
#define BIT_WORDS(n)  (((n) + BIT_WORD_BITS - 1u) / BIT_WORD_BITS)

static bool bit_test(const unsigned long *bits, unsigned bit) {
    return (bits[bit / BIT_WORD_BITS] & (1UL << (bit % BIT_WORD_BITS))) != 0;
}

static bool probe_evdev(int fd, rc_usb_device *dev, rc_input *input) {
    struct input_id id = {0};
    if (ioctl(fd, EVIOCGID, &id) < 0 || id.bustype != BUS_USB) return false;

    unsigned long ev_bits[BIT_WORDS(EV_MAX + 1)] = {0};
    unsigned long abs_bits[BIT_WORDS(ABS_MAX + 1)] = {0};
    unsigned long key_bits[BIT_WORDS(KEY_MAX + 1)] = {0};
    unsigned long key_state[BIT_WORDS(KEY_MAX + 1)] = {0};

    if (ioctl(fd, EVIOCGBIT(0, sizeof ev_bits), ev_bits) < 0) return false;
    if (!bit_test(ev_bits, EV_ABS)) return false;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs_bits), abs_bits) < 0) return false;

    unsigned axes = 0, buttons = 0;
    if (input) {
        input->count = 0;
        memset(input->channels, 0, sizeof input->channels);
    }

    for (unsigned code = 0; code <= ABS_MAX; ++code) {
        if (!bit_test(abs_bits, code)) continue;
        struct input_absinfo abs = {0};
        if (ioctl(fd, EVIOCGABS(code), &abs) < 0 || abs.maximum <= abs.minimum) continue;
        ++axes;
        if (input && input->count < RC_MAX_CHANNELS) {
            rc_channel *ch = &input->channels[input->count++];
            snprintf(ch->label, sizeof ch->label, "Axis %u", axes);
            ch->code = (int)code;
            ch->min = abs.minimum;
            ch->max = abs.maximum;
            ch->value = abs.value;
            ch->button = false;
        }
    }
    if (axes < 4) return false; /* Ignore USB mice, keyboards, audio buttons. */

    if (bit_test(ev_bits, EV_KEY) &&
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key_bits), key_bits) >= 0) {
        bool have_state = ioctl(fd, EVIOCGKEY(sizeof key_state), key_state) >= 0;
        for (unsigned code = BTN_MISC; code <= KEY_MAX; ++code) {
            if (!bit_test(key_bits, code)) continue;
            ++buttons;
            if (input && input->count < RC_MAX_CHANNELS) {
                rc_channel *ch = &input->channels[input->count++];
                snprintf(ch->label, sizeof ch->label, "BTN %u", buttons);
                ch->code = (int)code;
                ch->min = 0;
                ch->max = 1;
                ch->value = (have_state && bit_test(key_state, code)) ? 1 : 0;
                ch->button = true;
            }
        }
    }

    char name[64] = "";
    if (ioctl(fd, EVIOCGNAME(sizeof name), name) < 0 || !name[0])
        snprintf(name, sizeof name, "USB Controller");
    name[sizeof name - 1] = '\0';

    if (dev) {
        snprintf(dev->name, sizeof dev->name, "%s", name);
        dev->axes = axes;
        dev->buttons = buttons;
    }
    if (input) {
        snprintf(input->name, sizeof input->name, "%s", name);
        snprintf(input->mac, sizeof input->mac, "USB:%04X:%04X",
                 (unsigned)id.vendor, (unsigned)id.product);
    }
    return true;
}

int rc_usb_discover(rc_usb_device *out, int max_out) {
    if (!out || max_out <= 0) return 0;
    int found = 0;
    for (int i = 0; i < USB_EVENT_SCAN_MAX && found < max_out; ++i) {
        char path[64];
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        rc_usb_device dev = {0};
        if (probe_evdev(fd, &dev, NULL)) {
            snprintf(dev.path, sizeof dev.path, "%s", path);
            out[found++] = dev;
        }
        close(fd);
    }
    return found;
}

bool rc_usb_connect(rc_input *input, const char *path) {
    if (!input) return false;
    rc_close(input);

    char chosen[64] = "";
    if (path && path[0]) {
        snprintf(chosen, sizeof chosen, "%s", path);
    } else {
        rc_usb_device dev = {0};
        if (rc_usb_discover(&dev, 1) <= 0) {
            input->transport = RC_TRANSPORT_USB;
            input->status = RC_WAITING;
            return false;
        }
        snprintf(chosen, sizeof chosen, "%s", dev.path);
    }

    int fd = open(chosen, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        input->transport = RC_TRANSPORT_USB;
        input->status = errno == EACCES ? RC_NO_ACCESS : RC_WAITING;
        return false;
    }
    if (!probe_evdev(fd, NULL, input)) {
        close(fd);
        input->transport = RC_TRANSPORT_USB;
        input->status = RC_WAITING;
        return false;
    }

    input->transport = RC_TRANSPORT_USB;
    input->fd = fd;
    input->hci_fd = -1;
    input->ble_conn_handle = 0;
    input->ble_report_handle = 0;
    input->status = RC_CONNECTED;
    snprintf(input->usb_path, sizeof input->usb_path, "%s", chosen);
    input->since_ms = tgc_mono_ms();
    input->reported = true; /* Initial EVIOCGABS/EVIOCGKEY values are already live. */
    tgc_log('I', "rc_bridge", "USB HID connected: %s [%s] (%u channels)",
            input->name, input->usb_path, input->count);
    return true;
}

bool rc_adopt_usb(rc_input *input, int fd, const char *name, const char *path) {
    if (!input) return false;
    memset(input, 0, sizeof *input);
    input->transport = RC_TRANSPORT_USB;
    input->fd = -1;
    input->hci_fd = -1;
    input->status = RC_WAITING;
    if (fd < 0) return false;

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (!probe_evdev(fd, NULL, input)) {
        close(fd);
        return false;
    }
    input->fd = fd;
    input->status = RC_CONNECTED;
    if (name && name[0]) snprintf(input->name, sizeof input->name, "%s", name);
    if (!input->mac[0]) snprintf(input->mac, sizeof input->mac, "USB");
    if (path && path[0]) snprintf(input->usb_path, sizeof input->usb_path, "%s", path);
    input->since_ms = tgc_mono_ms();
    input->reported = true;
    return true;
}

void rc_usb_close(rc_input *input) {
    if (!input) return;
    if (input->fd >= 0) {
        close(input->fd);
        input->fd = -1;
    }
    input->hci_fd = -1;
    input->status = RC_WAITING;
    input->count = 0;
    input->reported = false;
}

bool rc_usb_update(rc_input *input, int timeout_ms) {
    if (!input || input->fd < 0) return false;
    if (timeout_ms > 0) {
        struct pollfd p = {.fd = input->fd, .events = POLLIN};
        int r = poll(&p, 1, timeout_ms);
        if (r < 0) return false;
        if (r == 0) return false;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) goto disconnected;
    }

    bool changed = false;
    struct input_event evs[64];
    for (;;) {
        ssize_t n = read(input->fd, evs, sizeof evs);
        if (n > 0) {
            size_t count = (size_t)n / sizeof evs[0];
            for (size_t k = 0; k < count; ++k) {
                const struct input_event *ev = &evs[k];
                if (ev->type == EV_ABS) {
                    for (unsigned i = 0; i < input->count; ++i) {
                        if (!input->channels[i].button && input->channels[i].code == ev->code) {
                            input->channels[i].value = ev->value;
                            changed = true;
                            break;
                        }
                    }
                } else if (ev->type == EV_KEY) {
                    for (unsigned i = 0; i < input->count; ++i) {
                        if (input->channels[i].button && input->channels[i].code == ev->code) {
                            input->channels[i].value = ev->value ? 1 : 0;
                            changed = true;
                            break;
                        }
                    }
                }
            }
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        goto disconnected;
    }
    return changed;

disconnected:
    tgc_log('I', "rc_bridge", "USB HID disconnected: %s", input->usb_path);
    rc_usb_close(input);
    return true;
}

#else

int rc_usb_discover(rc_usb_device *out, int max_out) { (void)out; (void)max_out; return 0; }
bool rc_usb_connect(rc_input *input, const char *path) { (void)input; (void)path; return false; }
bool rc_adopt_usb(rc_input *input, int fd, const char *name, const char *path) {
    (void)input; (void)name; (void)path;
    if (fd >= 0) close(fd);
    return false;
}
void rc_usb_close(rc_input *input) { if (input) input->fd = -1; }
bool rc_usb_update(rc_input *input, int timeout_ms) { (void)input; (void)timeout_ms; return false; }

#endif
