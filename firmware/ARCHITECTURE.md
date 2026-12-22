# RC Bridge — Architecture

## Data Path

```text
ELRS / EdgeTX Controller (BLE HID or USB OTG evdev)
  -> rc_bridge (UI) / rc_relay (background real-time relay)
  -> DUSS IPC (dst_host = 0x0600, cmd_set = 0x40)
  -> dji_gfsk_agent (0x0e03) -> SPIM0 (1031 B, 8 MHz)
  -> Custom nRF52810 Firmware (RCBR/2.4)
  -> UARTE0 EasyDMA (921600 8N1, P0.12) -> Baseband -> Air Unit / Aircraft
```

## 13-Byte Stick Frame Layout (`src/shared/s2_codec.c`)

- `payload[0]`: `0x00`
- `payload[1..6]`: 4 × 11-bit little-endian stick axes (Roll, Pitch, Throttle, Yaw) scaled to `364` (1000 us) .. `1024` (1500 us) .. `1684` (2000 us)
- `payload[7]`: Gimbal dial (`0x16` .. `0x40` center .. `0x69`)
- `payload[8]`: `0x00`
- `payload[9]`: Protocol mode marker (`(payload[9] >> 2) & 7`)
  - `0x10` (mode 4): O4 / O4 Pro / O3 Air Unit SBUS mode (`za530*`, `wm1695`)
  - `0x0c` (mode 3): Avata 2 / DJI consumer drone mode (`wa520`, `wa521`, etc.)
- `payload[10]`: CH6 (bits 7:6, Start/Stop), CH7 (1:0), CH8 (3:2), CH9 (5:4)
- `payload[11]`: CH10 (1:0, C1), CH11 (3:2, Cam 3-pos), CH12 (5:4), CH13 (7:6)
- `payload[12]`: CH5 (bits 3:2, Mode N/S/M), Pause/RTH (bit 4, `0x10`), Record (bit 0, `0x01`)

## Private Host → nRF DUML Commands (`cmd_set = 0x40`)

| `cmd_id` | Name | Payload | Behavior |
| :---: | :--- | :--- | :--- |
| `0x01` | `RC_CID_STICK` | 13 bytes | Updates live stick buffer and triggers one UARTE0 DMA frame |
| `0x02` | `RC_CID_KEEPALIVE` | 0 bytes | Idle keepalive |
| `0x03` | `RC_CID_PROBE` | 0 bytes | Replies with version string (`RCBR/2.4`) |
| `0x04` | `RC_CID_SIGNAL` | 2 bytes (`rssi_abs`, `quality`) | Updates 50 Hz `0x69` link status telemetry |
| `0xFE` | `RC_CID_REFLASH` | 0 bytes | Sets `GPREGRET = 0xB1` and resets into DFU bootloader |

## Firmware Build (`firmware/build.sh`)

- Target: Cortex-M4 (`armv7em-none-eabi`, `-mthumb -mfloat-abi=soft -Os`)
- Flash origin: `0x1000` (Nordic MBR occupies `0x0..0x1000`), initial SP `0x20005678`
- Outputs `firmware/out/nrf_fw.bin(.md5)` and copies them to `assets/nrf_fw.bin(.md5)`
