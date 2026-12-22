/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "input.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tgc.h"

#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>

/* Minimal Linux Bluetooth / HCI / L2CAP definitions (zero external BlueZ headers). */
#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH          31
#endif
#define BTPROTO_L2CAP         0
#define BTPROTO_HCI           1
#define SOL_HCI               0
#define HCI_FILTER            2
#define HCIGETDEVINFO         _IOR('H', 211, int)
#define HCIGETCONNLIST        _IOR('H', 212, int)
#define LE_LINK               0x80
#define SOL_BLUETOOTH         274
#define BT_SECURITY           4
#define BT_SECURITY_MEDIUM    2   /* encrypted, no MITM protection: Just Works pairing */
#define HCI_UP                0
#define HCI_COMMAND_PKT       0x01
#define HCI_EVENT_PKT         0x04
#define EVT_DISCONN_COMPLETE  0x05
#define EVT_CMD_COMPLETE      0x0e
#define EVT_CMD_STATUS        0x0f
#define EVT_LE_META           0x3e
#define EVT_LE_CONN_COMPLETE  0x01
#define EVT_LE_ADV_REPORT     0x02

#define OGF_LINK_CTL          0x01
#define OCF_DISCONNECT        0x0006
#define OGF_LE_CTL            0x08
#define OCF_LE_SET_SCAN_PARAMS 0x000b
#define OCF_LE_SET_SCAN_ENABLE 0x000c
#define OCF_LE_CREATE_CONN     0x000d
#define OCF_LE_CREATE_CONN_CANCEL 0x000e
#define OCF_LE_CONN_UPDATE    0x0013
#define EVT_LE_CONN_UPDATE_COMPLETE 0x03

#define BDADDR_LE_PUBLIC      1
#define BDADDR_LE_RANDOM      2
#define ATT_CID               4

typedef struct { uint8_t b[6]; } __attribute__((packed)) bdaddr_t;

struct sockaddr_hci {
    sa_family_t hci_family;
    uint16_t hci_dev;
    uint16_t hci_channel;
};

struct sockaddr_l2 {
    sa_family_t l2_family;
    uint16_t l2_psm;
    bdaddr_t l2_bdaddr;
    uint16_t l2_cid;
    uint8_t l2_bdaddr_type;
};

struct hci_filter {
    uint32_t type_mask;
    uint32_t event_mask[2];
    uint16_t opcode;
};

struct hci_dev_info {
    uint16_t dev_id;
    char name[8];
    bdaddr_t bdaddr;
    uint32_t flags;
    uint8_t type;
    uint8_t features[8];
    uint32_t pkt_type;
    uint32_t link_policy;
    uint32_t link_mode;
    uint16_t acl_mtu;
    uint16_t acl_pkts;
    uint16_t sco_mtu;
    uint16_t sco_pkts;
    uint32_t stat[10];
};

/* Per-attempt connection warnings; the relay retries every second and logs its own summary. */
static bool g_quiet;
void rc_input_quiet(bool quiet) { g_quiet = quiet; }
#define WARN(...) do { if (!g_quiet) tgc_log('W', "rc_bridge", __VA_ARGS__); } while (0)

static void format_mac(const uint8_t addr[6], char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
}

struct hci_conn_info {
    uint16_t handle;
    bdaddr_t bdaddr;
    uint8_t type, out;
    uint16_t state;
    uint32_t link_mode;
};

struct hci_conn_list_req {
    uint16_t dev_id, conn_num;
    struct hci_conn_info conn_info[8];
};

struct bt_security {
    uint8_t level, key_size;
};

/* The kernel's list of LE links on hci0, whoever made them. */
static int le_links(int hci_fd, struct hci_conn_info *out, int max) {
    struct hci_conn_list_req req = {.dev_id = 0, .conn_num = 8};
    if (ioctl(hci_fd, HCIGETCONNLIST, &req) < 0) return -1;
    int n = 0;
    for (int i = 0; i < req.conn_num && i < 8 && n < max; ++i)
        if (req.conn_info[i].type == LE_LINK) out[n++] = req.conn_info[i];
    return n;
}

static uint16_t cmd_opcode(uint16_t ogf, uint16_t ocf) {
    return (uint16_t)((ogf << 10) | (ocf & 0x03ff));
}

static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static int hci_send_cmd(int hci_fd, uint16_t ogf, uint16_t ocf,
                        const void *params, uint8_t plen) {
    uint8_t buf[260];
    uint16_t op = cmd_opcode(ogf, ocf);
    buf[0] = HCI_COMMAND_PKT;
    buf[1] = (uint8_t)(op & 0xff);
    buf[2] = (uint8_t)(op >> 8);
    buf[3] = plen;
    if (plen && params) memcpy(buf + 4, params, plen);
    return write(hci_fd, buf, (size_t)plen + 4) == (ssize_t)plen + 4 ? 0 : -1;
}

static void hci_disconnect_handle(int hci_fd, uint16_t handle) {
    if (hci_fd < 0 || !handle) return;
    uint8_t params[3] = { (uint8_t)(handle & 0xff), (uint8_t)(handle >> 8), 0x13 };
    (void)hci_send_cmd(hci_fd, OGF_LINK_CTL, OCF_DISCONNECT, params, sizeof params);
}

void rc_close(rc_input *input) {
    if (input->fd >= 0) close(input->fd);
    if (input->hci_fd >= 0) {
        if (input->ble_conn_handle) hci_disconnect_handle(input->hci_fd, input->ble_conn_handle);
        close(input->hci_fd);
    }
    input->fd = -1;
    input->hci_fd = -1;
    input->ble_conn_handle = 0;
    input->ble_report_handle = 0;
    input->status = RC_WAITING;
    input->count = 0;
    input->name[0] = '\0';
    input->mac[0] = '\0';
    input->usb_path[0] = '\0';
}

static int open_hci0(bdaddr_t *local_addr, int *err_out) {
    int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (fd < 0) {
        if (err_out) *err_out = errno;
        return -1;
    }
    struct hci_dev_info di = { .dev_id = 0 };
    if (ioctl(fd, HCIGETDEVINFO, &di) < 0) {
        if (err_out) *err_out = errno;
        close(fd);
        return -1;
    }
    if ((di.flags & (1u << HCI_UP)) == 0) {
        if (err_out) *err_out = ENETDOWN;
        close(fd);
        return -1;
    }
    struct sockaddr_hci addr = { .hci_family = AF_BLUETOOTH, .hci_dev = 0, .hci_channel = 0 };
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        if (err_out) *err_out = errno;
        close(fd);
        return -1;
    }
    struct hci_filter flt;
    memset(&flt, 0, sizeof flt);
    flt.type_mask = 1u << HCI_EVENT_PKT;
    flt.event_mask[0] = (1u << EVT_CMD_COMPLETE) | (1u << EVT_CMD_STATUS) |
                        (1u << EVT_DISCONN_COMPLETE);
    flt.event_mask[1] = 1u << (EVT_LE_META - 32);
    (void)setsockopt(fd, SOL_HCI, HCI_FILTER, &flt, sizeof flt);
    if (local_addr) *local_addr = di.bdaddr;
    return fd;
}

static bool adv_is_hid_controller(const uint8_t *ad, size_t len, char *name, size_t name_sz) {
    bool has_hid_uuid = false;
    bool name_match = false;
    size_t i = 0;
    while (i + 1 < len) {
        uint8_t flen = ad[i];
        if (flen == 0 || i + 1 + flen > len) break;
        uint8_t ftype = ad[i + 1];
        const uint8_t *val = ad + i + 2;
        size_t vlen = (size_t)flen - 1;
        if (ftype == 0x02 || ftype == 0x03) {
            for (size_t j = 0; j + 1 < vlen; j += 2)
                if (le16(val + j) == 0x1812) has_hid_uuid = true;
        } else if (ftype == 0x08 || ftype == 0x09) {
            size_t n = vlen < name_sz - 1 ? vlen : name_sz - 1;
            memcpy(name, val, n);
            name[n] = '\0';
            if (strstr(name, "ELRS") || strstr(name, "Joystick") ||
                strstr(name, "ExpressLRS") || strstr(name, "Gamepad"))
                name_match = true;
        }
        i += 1 + (size_t)flen;
    }
    return has_hid_uuid || name_match;
}

static int cmp_device_rssi_desc(const void *a, const void *b) {
    const rc_ble_device *da = a, *db = b;
    if (db->rssi != da->rssi) return (int)db->rssi - (int)da->rssi;
    return strcmp(da->mac_str, db->mac_str);
}

int rc_ble_discover(rc_ble_device *out, int max_out, int duration_ms, rc_status *status_out) {
    int err = 0;
    int hci_fd = open_hci0(NULL, &err);
    if (hci_fd < 0) {
        if (status_out) *status_out = (err == EACCES || err == EPERM) ? RC_NO_ACCESS : RC_UNAVAILABLE;
        return -1;
    }

    uint8_t disable[2] = { 0x00, 0x00 };
    (void)hci_send_cmd(hci_fd, OGF_LE_CTL, OCF_LE_SET_SCAN_ENABLE, disable, sizeof disable);

    uint8_t params[7] = { 0x01, 0x10, 0x00, 0x10, 0x00, 0x00, 0x00 };
    (void)hci_send_cmd(hci_fd, OGF_LE_CTL, OCF_LE_SET_SCAN_PARAMS, params, sizeof params);
    uint8_t enable[2] = { 0x01, 0x00 };
    if (hci_send_cmd(hci_fd, OGF_LE_CTL, OCF_LE_SET_SCAN_ENABLE, enable, sizeof enable) < 0) {
        close(hci_fd);
        if (status_out) *status_out = RC_WAITING;
        return 0;
    }

    int count = 0;
    int64_t deadline = tgc_mono_ms() + duration_ms;
    while (true) {
        int64_t rem = deadline - tgc_mono_ms();
        if (rem <= 0) break;
        struct pollfd p = { .fd = hci_fd, .events = POLLIN };
        if (poll(&p, 1, (int)rem) <= 0) break;
        uint8_t pkt[264];
        ssize_t n = read(hci_fd, pkt, sizeof pkt);
        if (n < 14 || pkt[0] != HCI_EVENT_PKT || pkt[1] != EVT_LE_META || pkt[3] != EVT_LE_ADV_REPORT)
            continue;
        uint8_t reports = pkt[4];
        size_t off = 5;
        for (uint8_t r = 0; r < reports && off + 10 <= (size_t)n; ++r) {
            uint8_t atype = pkt[off + 1];
            const uint8_t *addr = pkt + off + 2;
            uint8_t dlen = pkt[off + 8];
            if (off + 9 + dlen + 1 > (size_t)n) break;
            int8_t rssi = (int8_t)pkt[off + 9 + dlen];
            char cand[48] = "";
            bool is_hid = adv_is_hid_controller(pkt + off + 9, dlen, cand, sizeof cand);
            int idx = -1;
            for (int k = 0; k < count; ++k) {
                if (memcmp(out[k].addr, addr, 6) == 0) { idx = k; break; }
            }
            if (idx >= 0) {
                /* Update existing entry with stronger/newer RSSI and name if available. */
                out[idx].rssi = rssi;
                if (cand[0]) snprintf(out[idx].name, sizeof out[idx].name, "%s", cand);
            } else if (is_hid && count < max_out) {
                rc_ble_device *d = &out[count++];
                memset(d, 0, sizeof *d);
                memcpy(d->addr, addr, 6);
                d->addr_type = (atype == 0) ? BDADDR_LE_PUBLIC : BDADDR_LE_RANDOM;
                d->rssi = rssi;
                format_mac(d->addr, d->mac_str);
                snprintf(d->name, sizeof d->name, "%s", cand[0] ? cand : "BLE HID");
            }
            off += 9 + (size_t)dlen + 1;
        }
    }
    (void)hci_send_cmd(hci_fd, OGF_LE_CTL, OCF_LE_SET_SCAN_ENABLE, disable, sizeof disable);
    close(hci_fd);

    if (count > 1) qsort(out, (size_t)count, sizeof out[0], cmp_device_rssi_desc);
    if (status_out) *status_out = RC_WAITING;
    return count;
}

static bool ble_hci_connect(int hci_fd, const bdaddr_t *peer, uint8_t peer_type,
                            uint16_t *handle_out) {
    uint8_t params[25];
    memset(params, 0, sizeof params);
    params[0] = 0x10; params[1] = 0x00;  /* scan interval */
    params[2] = 0x10; params[3] = 0x00;  /* scan window */
    params[4] = 0x00;                    /* filter policy */
    params[5] = (peer_type == BDADDR_LE_PUBLIC) ? 0x00 : 0x01;
    memcpy(params + 6, peer->b, 6);
    params[12] = 0x00;                   /* own addr type: public */
    params[13] = 0x06; params[14] = 0x00;/* min conn interval 7.5 ms */
    params[15] = 0x06; params[16] = 0x00;/* max conn interval 7.5 ms */
    params[17] = 0x00; params[18] = 0x00;/* latency */
    params[19] = 0x90; params[20] = 0x01;/* supervision timeout 4000 ms */
    params[21] = 0x01; params[22] = 0x00;
    params[23] = 0x01; params[24] = 0x00;

    if (hci_send_cmd(hci_fd, OGF_LE_CTL, OCF_LE_CREATE_CONN, params, sizeof params) < 0) {
        WARN( "LE Create Connection could not be sent: %s", strerror(errno));
        return false;
    }

    int64_t deadline = tgc_mono_ms() + 3000;
    while (true) {
        int64_t rem = deadline - tgc_mono_ms();
        if (rem <= 0) break;
        struct pollfd p = { .fd = hci_fd, .events = POLLIN };
        if (poll(&p, 1, (int)rem) <= 0) break;
        uint8_t pkt[264];
        ssize_t n = read(hci_fd, pkt, sizeof pkt);
        if (n >= 19 && pkt[0] == HCI_EVENT_PKT && pkt[1] == EVT_LE_META &&
            pkt[3] == EVT_LE_CONN_COMPLETE) {
            if (pkt[4] == 0x00) {
                *handle_out = le16(pkt + 5);
                return true;
            }
            WARN( "LE connection failed, HCI status 0x%02x", pkt[4]);
            return false;
        }
    }
    (void)hci_send_cmd(hci_fd, OGF_LE_CTL, OCF_LE_CREATE_CONN_CANCEL, NULL, 0);
    WARN( "No answer from the controller in 3 s (not advertising? restart its BLE joystick)");
    return false;
}

/*
 * The controller is also a GATT client: after connecting it may query the goggles (MTU,
 * services). We have no GATT server, but an unanswered request stalls its ATT bearer until
 * the 30 s ATT timeout, during which it may send no reports. Answer every request at once:
 * MTU with the default 23, anything else with an error. Returns true if `pdu` was handled.
 */
static bool att_answer_peer(int fd, const uint8_t *pdu, ssize_t n) {
    if (n < 1) return false;
    uint8_t op = pdu[0];
    if (op == 0x1d) {                      /* indication: confirm it */
        uint8_t confirm = 0x1e;
        (void)write(fd, &confirm, 1);
        return false;                      /* the caller may still read its value */
    }
    if ((op & 1) || (op & 0x40) || op == 0x1e) return false;   /* response, command, confirm */
    uint8_t rsp[5];
    size_t len;
    if (op == 0x02) {                      /* Exchange MTU */
        rsp[0] = 0x03; rsp[1] = 23; rsp[2] = 0;
        len = 3;
    } else {
        uint16_t handle = n >= 3 ? le16(pdu + 1) : 0;
        bool discovery = op == 0x04 || op == 0x06 || op == 0x08 || op == 0x10;
        rsp[0] = 0x01; rsp[1] = op;
        rsp[2] = (uint8_t)handle; rsp[3] = (uint8_t)(handle >> 8);
        rsp[4] = discovery ? 0x0a : 0x06;  /* Attribute Not Found / Request Not Supported */
        len = 5;
    }
    (void)write(fd, rsp, len);
    tgc_log('I', "rc_bridge", "Answered controller ATT request 0x%02x", op);
    return true;
}

static int att_exchange(int fd, const uint8_t *req, size_t rlen, uint8_t *rsp, size_t max) {
    if (write(fd, req, rlen) != (ssize_t)rlen) return -1;
    for (int tries = 0; tries < 16; ++tries) {
        ssize_t n = read(fd, rsp, max);
        if (n <= 0) return -1;
        if (rsp[0] == 0x1b || rsp[0] == 0x1d) {
            (void)att_answer_peer(fd, rsp, n);
            continue;
        }
        if (att_answer_peer(fd, rsp, n)) continue;
        return (int)n;
    }
    return -1;
}

static bool ble_discover_hid(int fd, uint16_t *report_val, uint16_t *report_cccd) {
    uint8_t rsp[256];
    uint16_t start = 0x0001, hid_start = 0, hid_end = 0;
    while (start != 0) {
        uint8_t req[7] = { 0x10, (uint8_t)(start & 0xff), (uint8_t)(start >> 8),
                           0xff, 0xff, 0x00, 0x28 };
        int n = att_exchange(fd, req, sizeof req, rsp, sizeof rsp);
        if (n < 2 || rsp[0] != 0x11) break;
        int elen = rsp[1];
        uint16_t last_end = 0;
        for (int off = 2; off + elen <= n; off += elen) {
            uint16_t s = le16(rsp + off), e = le16(rsp + off + 2);
            last_end = e;
            if (elen == 6 && le16(rsp + off + 4) == 0x1812) {
                hid_start = s;
                hid_end = e;
                break;
            }
        }
        if (hid_start || last_end == 0xffff || last_end < start) break;
        start = (uint16_t)(last_end + 1);
    }
    if (!hid_start) return false;

    *report_val = 0;
    *report_cccd = 0;
    uint16_t cur = hid_start;
    while (cur <= hid_end && !*report_cccd) {
        uint8_t req[5] = { 0x04, (uint8_t)(cur & 0xff), (uint8_t)(cur >> 8),
                           (uint8_t)(hid_end & 0xff), (uint8_t)(hid_end >> 8) };
        int n = att_exchange(fd, req, sizeof req, rsp, sizeof rsp);
        if (n < 2 || rsp[0] != 0x05) break;
        int fmt = rsp[1];
        int step = (fmt == 1) ? 4 : 18;
        uint16_t last = cur;
        for (int off = 2; off + step <= n; off += step) {
            uint16_t h = le16(rsp + off);
            last = h;
            if (fmt == 1) {
                uint16_t uuid = le16(rsp + off + 2);
                if (uuid == 0x2a4d && !*report_val) *report_val = h;
                else if (uuid == 0x2902 && *report_val && !*report_cccd) {
                    *report_cccd = h;
                    break;
                }
            }
        }
        if (last >= hid_end) break;
        cur = (uint16_t)(last + 1);
    }
    if (!*report_val || !*report_cccd) return false;

    uint8_t wreq[5] = { 0x12, (uint8_t)(*report_cccd & 0xff), (uint8_t)(*report_cccd >> 8),
                        0x01, 0x00 };
    int wn = att_exchange(fd, wreq, sizeof wreq, rsp, sizeof rsp);
    return wn >= 1 && rsp[0] == 0x13;
}

static void init_elrs_channels(rc_input *input) {
    input->count = 16;
    for (unsigned i = 0; i < 8; ++i) {
        rc_channel *ch = &input->channels[i];
        *ch = (rc_channel){ .code = (int)i, .value = 16384,
                            .min = 0, .max = 32767, .button = false };
        snprintf(ch->label, sizeof ch->label, "Axis %u", i + 1);
    }
    for (unsigned i = 0; i < 8; ++i) {
        rc_channel *ch = &input->channels[8 + i];
        *ch = (rc_channel){ .code = (int)(8 + i), .value = 0,
                            .min = 0, .max = 1, .button = true };
        snprintf(ch->label, sizeof ch->label, "BTN %u", i + 1);
    }
}

static bool parse_elrs_report(rc_input *input, const uint8_t *payload, size_t len) {
    if (len < 17 || input->count < 16) return false;
    uint8_t buttons = payload[0];
    for (unsigned i = 0; i < 8; ++i) {
        /* int16 axes: 0..32767 on the controllers seen so far; newer BLE gamepad builds use
         * -32768..32767. A negative value switches the axis to the signed range. */
        int val = (int16_t)le16(payload + 1 + i * 2);
        if (val < input->channels[i].min) input->channels[i].min = -32768;
        input->channels[i].value = val;
    }
    for (unsigned i = 0; i < 8; ++i) {
        int val = (buttons >> i) & 1;
        input->channels[8 + i].value = val;
    }
    /* A repeated report is still fresh input: the radio must keep sending at a fixed rate. */
    return true;
}

/*
 * Ask for the shortest BLE connection interval, 7.5 ms: reports can only leave the controller
 * once per interval. ESP32-BLE-Gamepad asks for 7.5-8.75 ms right after connecting and
 * controllers tend to pick 8.75; this request comes after it. The controller may refuse;
 * the interval in effect is logged either way.
 */
static void request_short_interval(int hci_fd, uint16_t handle) {
    uint8_t p[14] = {
        (uint8_t)handle, (uint8_t)(handle >> 8),
        0x06, 0x00, 0x06, 0x00,     /* min, max interval: 6 x 1.25 ms */
        0x00, 0x00,                 /* latency */
        0x58, 0x02,                 /* supervision timeout 6 s, as the controller asks */
        0x00, 0x00, 0x00, 0x00,     /* CE length */
    };
    if (hci_send_cmd(hci_fd, OGF_LE_CTL, OCF_LE_CONN_UPDATE, p, sizeof p) < 0) return;
    int64_t deadline = tgc_mono_ms() + 1500;
    for (;;) {
        int64_t rem = deadline - tgc_mono_ms();
        if (rem <= 0) break;
        struct pollfd pf = {.fd = hci_fd, .events = POLLIN};
        if (poll(&pf, 1, (int)rem) <= 0) break;
        uint8_t pkt[264];
        ssize_t n = read(hci_fd, pkt, sizeof pkt);
        if (n >= 10 && pkt[0] == HCI_EVENT_PKT && pkt[1] == EVT_LE_META &&
            pkt[3] == EVT_LE_CONN_UPDATE_COMPLETE && le16(pkt + 5) == handle) {
            unsigned interval = le16(pkt + 7);
            tgc_log('I', "rc_bridge", "BLE connection interval %u.%02u ms (status 0x%02x)",
                    interval * 125 / 100, interval * 125 % 100, pkt[4]);
            return;
        }
    }
    tgc_log('I', "rc_bridge", "BLE connection interval: no update reported (kept as negotiated)");
}

bool rc_connect_device(rc_input *input, const uint8_t addr[6], uint8_t addr_type, const char *name) {
    rc_close(input);
    bdaddr_t local_addr = {{0}}, peer = {{0}};
    memcpy(peer.b, addr, 6);
    int err = 0;
    int hci_fd = open_hci0(&local_addr, &err);
    if (hci_fd < 0) {
        input->status = (err == EACCES || err == EPERM) ? RC_NO_ACCESS : RC_UNAVAILABLE;
        return false;
    }

    /* A link to this controller may already exist (e.g. left by an earlier process): reuse it. */
    uint16_t conn_handle = 0;
    struct hci_conn_info links[8];
    int nlinks = le_links(hci_fd, links, 8);
    for (int i = 0; i < nlinks; ++i)
        if (memcmp(links[i].bdaddr.b, addr, 6) == 0) conn_handle = links[i].handle;
    if (conn_handle) {
        tgc_log('I', "rc_bridge", "Reusing the existing link to the controller (handle=%u)", conn_handle);
    } else if (!ble_hci_connect(hci_fd, &peer, addr_type, &conn_handle)) {
        close(hci_fd);
        input->status = RC_WAITING;
        return false;
    }

    /* HID controllers ask for an encrypted link and, unanswered, wait out the 30 s SMP
     * timeout before sending reports. Ask for encryption first (Just Works); if the
     * controller refuses, fall back to a plain link. */
    for (int secure = 1; secure >= 0; --secure) {
    int64_t t0 = tgc_mono_ms();
    int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET | SOCK_CLOEXEC, BTPROTO_L2CAP);
    if (fd < 0) {
        hci_disconnect_handle(hci_fd, conn_handle);
        close(hci_fd);
        input->status = RC_WAITING;
        return false;
    }

    struct timeval tv = { .tv_sec = 3, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    struct sockaddr_l2 src = {
        .l2_family = AF_BLUETOOTH, .l2_cid = ATT_CID,
        .l2_bdaddr = local_addr, .l2_bdaddr_type = BDADDR_LE_PUBLIC,
    };
    struct sockaddr_l2 dst = {
        .l2_family = AF_BLUETOOTH, .l2_cid = ATT_CID,
        .l2_bdaddr = peer, .l2_bdaddr_type = addr_type,
    };

    uint16_t report_val = 0, report_cccd = 0;
    struct bt_security sec = {.level = BT_SECURITY_MEDIUM};
    if (bind(fd, (struct sockaddr *)&src, sizeof src) < 0 ||
        (secure && setsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &sec, sizeof sec) < 0) ||
        connect(fd, (struct sockaddr *)&dst, sizeof dst) < 0 ||
        !ble_discover_hid(fd, &report_val, &report_cccd)) {
        int err = errno;
        close(fd);
        if (secure) {
            WARN( "Encrypted ATT setup failed (%s); trying without", strerror(err));
            continue;
        }
        WARN( "HID service setup failed: %s", strerror(err));
        hci_disconnect_handle(hci_fd, conn_handle);
        close(hci_fd);
        input->status = RC_WAITING;
        return false;
    }
    tgc_log('I', "rc_bridge", "ATT ready in %lld ms (%s)", (long long)(tgc_mono_ms() - t0),
            secure ? "encryption requested" : "unencrypted");

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    input->transport = RC_TRANSPORT_BLE;
    input->fd = fd;
    input->hci_fd = hci_fd;
    input->ble_conn_handle = conn_handle;
    input->ble_report_handle = report_val;
    input->status = RC_CONNECTED;
    format_mac(addr, input->mac);
    snprintf(input->name, sizeof input->name, "%s", (name && name[0]) ? name : "BLE HID");
    init_elrs_channels(input);
    input->since_ms = tgc_mono_ms();
    input->reported = false;
    request_short_interval(hci_fd, conn_handle);
    tgc_log('I', "rc_bridge", "BLE HID connected: %s [%s] (handle=%u, report=0x%04x)",
            input->name, input->mac, conn_handle, report_val);
    return true;
    }
    return false;   /* not reached */
}

int rc_ble_links(rc_ble_link *out, int max) {
    int fd = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (fd < 0) return -1;
    struct hci_conn_info links[8];
    int n = le_links(fd, links, 8);
    close(fd);
    for (int i = 0; i < n && i < max; ++i) {
        out[i].handle = links[i].handle;
        format_mac(links[i].bdaddr.b, out[i].mac);
    }
    return n < max ? n : max;
}

void rc_adopt(rc_input *input, int att_fd, int hci_fd, uint16_t conn_handle, uint16_t report_handle,
              const char *name, const char *mac) {
    input->transport = RC_TRANSPORT_BLE;
    input->fd = att_fd;
    input->hci_fd = hci_fd;
    input->ble_conn_handle = conn_handle;
    input->ble_report_handle = report_handle;
    input->status = RC_CONNECTED;
    snprintf(input->name, sizeof input->name, "%s", name && name[0] ? name : "BLE HID");
    snprintf(input->mac, sizeof input->mac, "%s", mac ? mac : "");
    int flags = fcntl(att_fd, F_GETFL, 0);
    if (flags >= 0) (void)fcntl(att_fd, F_SETFL, flags | O_NONBLOCK);
    init_elrs_channels(input);
    input->since_ms = tgc_mono_ms();
    input->reported = false;
}

void rc_detach(rc_input *input) {
    input->ble_conn_handle = 0;   /* rc_close then sends no HCI disconnect */
    rc_close(input);
}

bool rc_update(rc_input *input, int timeout_ms) {
    if (input->fd < 0) return false;
    if (input->transport == RC_TRANSPORT_USB) return rc_usb_update(input, timeout_ms);
    struct pollfd p = { .fd = input->fd, .events = POLLIN };
    if (poll(&p, 1, timeout_ms) <= 0) return false;
    if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) goto disconnected;
    if (!(p.revents & POLLIN)) return false;

    bool changed = false;
    uint8_t pkt[64];
    for (unsigned reads = 0; reads < 32; ++reads) {
        ssize_t n = read(input->fd, pkt, sizeof pkt);
        if (n > 0) {
            if (att_answer_peer(input->fd, pkt, n)) continue;
            if (n >= 20 && (pkt[0] == 0x1b || pkt[0] == 0x1d) &&
                le16(pkt + 1) == input->ble_report_handle &&
                parse_elrs_report(input, pkt + 3, (size_t)(n - 3))) {
                changed = true;
                if (!input->reported) {
                    input->reported = true;
                    tgc_log('I', "rc_bridge", "First controller report %lld ms after taking the link",
                            (long long)(tgc_mono_ms() - input->since_ms));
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
    tgc_log('I', "rc_bridge", "BLE HID disconnected");
    rc_close(input);
    return true;
}

bool rc_read_ble_rssi(const rc_input *input, int8_t *rssi_dbm) {
    if (!input || !rssi_dbm || input->transport != RC_TRANSPORT_BLE ||
        input->fd < 0 || !input->ble_conn_handle) return false;
    int fd = open_hci0(NULL, NULL);
    if (fd < 0) return false;
    struct hci_filter flt;
    memset(&flt, 0, sizeof flt);
    flt.type_mask = 1u << HCI_EVENT_PKT;
    flt.event_mask[0] = 1u << EVT_CMD_COMPLETE;
    (void)setsockopt(fd, SOL_HCI, HCI_FILTER, &flt, sizeof flt);

    uint8_t params[2] = {
        (uint8_t)(input->ble_conn_handle & 0xffu),
        (uint8_t)(input->ble_conn_handle >> 8),
    };
    const uint16_t want_op = cmd_opcode(0x05u, 0x0005u); /* OGF_STATUS_PARAM / OCF_READ_RSSI */
    bool ok = false;
    if (hci_send_cmd(fd, 0x05u, 0x0005u, params, sizeof params) == 0) {
        int64_t deadline = tgc_mono_ms() + 15;
        while (tgc_mono_ms() < deadline) {
            int rem = (int)(deadline - tgc_mono_ms());
            if (rem < 1) rem = 1;
            struct pollfd p = {.fd = fd, .events = POLLIN};
            if (poll(&p, 1, rem) <= 0 || !(p.revents & POLLIN)) break;
            uint8_t pkt[64];
            ssize_t n = read(fd, pkt, sizeof pkt);
            if (n >= 10 && pkt[0] == HCI_EVENT_PKT && pkt[1] == EVT_CMD_COMPLETE &&
                le16(pkt + 4) == want_op && pkt[6] == 0 &&
                le16(pkt + 7) == input->ble_conn_handle) {
                *rssi_dbm = (int8_t)pkt[9];
                ok = true;
                break;
            }
        }
    }
    close(fd);
    return ok;
}
#else
void rc_close(rc_input *input) {
    input->fd = input->hci_fd = -1;
    input->ble_conn_handle = input->ble_report_handle = 0;
    input->status = RC_WAITING;
    input->count = 0;
    input->name[0] = input->mac[0] = '\0';
}

int rc_ble_discover(rc_ble_device *out, int max_out, int duration_ms, rc_status *status_out) {
    (void)out; (void)max_out; (void)duration_ms;
    if (status_out) *status_out = RC_UNAVAILABLE;
    return -1;
}

bool rc_connect_device(rc_input *input, const uint8_t addr[6], uint8_t addr_type, const char *name) {
    (void)addr; (void)addr_type; (void)name;
    input->status = RC_UNAVAILABLE;
    return false;
}

void rc_adopt(rc_input *input, int att_fd, int hci_fd, uint16_t conn_handle, uint16_t report_handle,
              const char *name, const char *mac) {
    (void)att_fd; (void)hci_fd; (void)conn_handle; (void)report_handle; (void)name; (void)mac;
    input->status = RC_UNAVAILABLE;
}

void rc_detach(rc_input *input) { rc_close(input); }
void rc_input_quiet(bool quiet) { (void)quiet; }

int rc_ble_links(rc_ble_link *out, int max) {
    (void)out; (void)max;
    return -1;
}

bool rc_update(rc_input *input, int timeout_ms) {
    (void)input; (void)timeout_ms;
    return false;
}

bool rc_read_ble_rssi(const rc_input *input, int8_t *rssi_dbm) {
    (void)input; (void)rssi_dbm;
    return false;
}
#endif
