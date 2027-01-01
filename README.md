# RC Bridge

> **WARNING — EXPERIMENTAL SOFTWARE, READ BEFORE USE**
>
> - **Experimental / Testing Stage:** This project is still in **alpha / experimental testing**. Do **not** install or flash it unless you fully understand and accept the risk of damaging your goggles.
> - **Risk of bricking the radio chip (stock remotes unusable):** This mod flashes custom firmware (`RCBR/2.5`) onto the goggles' on-board **Nordic nRF52810** 2.4 GHz RC co-processor. A firmware bug, power loss, mismatched hardware, or an incompatible goggles firmware version can **brick the radio chip or lock it out of DFU mode**, leaving **stock DJI remotes (DJI FPV Remote Controller 3, RC Motion 3, etc.) permanently unusable** unless the chip is physically recovered via SWD or repaired by DJI.
> - **Stock DJI remotes will stop working:** Even when everything works normally, while the custom nRF firmware is installed, **stock DJI remotes cannot connect to the goggles**. To use a stock DJI remote again, restore stock radio firmware directly in the RC Bridge UI (one-click, no PC needed, from the goggles' own on-device backup) or via **DJI Assistant 2** as a fallback (see [Restoring Stock Firmware](#restoring-stock-firmware-re-enabling-stock-dji-remotes) below; both paths are verified on Goggles 3).
> - **DJI Goggles 3 (`zv902`)** — The standard build targets firmware `01.00.1600`. The UI and `rc_flash` enforce the G3 hardware checks and refuse to flash Goggles N3.
> - **DJI Goggles N3 (`zv300`)** — On one N3, a tester confirmed USB control of a Neo 1 with the [experimental N3 custom build](n3/CUSTOM.md), then restored stock firmware and confirmed the DJI Motion Controller worked again. The standard G3 build still rejects N3.
> - **Tested aircraft:** Verified on **DJI O4 Air Unit (standard / Lite)**, **DJI O4 Air Unit Pro**, **DJI Avata 2**, and community-reported working on **DJI Neo**. Other air units (e.g. O3 Air Unit) should work in theory.
> - **Flight safety:** Always **remove propellers** before testing arming, channel mapping, failsafe, or cable hot-replug on the bench.
> - **Disclaimer:** Provided for educational and interoperability research purposes **"AS IS"** under **AGPL-3.0-or-later**, with no warranty of any kind. You assume all responsibility for hardware damage, flight safety, and compliance with local regulations.

## Overview

**RC Bridge** is a TinkerGlass mod for DJI Goggles 3 (`zv902`) that bridges external **Bluetooth LE HID** or **USB OTG HID (`evdev`)** controllers (such as ExpressLRS / EdgeTX radios) through the goggles' stock nRF → baseband UART link to:

- **DJI O4 / O4 Pro / O3 Air Units** (SBUS output to Betaflight / INAV flight controllers — automatically selects Mode 4 `0x10`)
- **DJI Avata 2** and compatible consumer drones (automatically selects Mode 3 `0x0c` with full RC3 switch/dial/button mapping)

## What Chip Is Flashed & Why

Inside DJI Goggles 3, a dedicated **Nordic nRF52810** co-processor handles the 2.4 GHz wireless link to stock DJI remotes and forwards decoded stick frames over a 921600 bps hardware UART directly into the goggles' video/control baseband.

- **What `RCBR/2.5` does:** It replaces the stock 2.4 GHz radio application on the **nRF52810** so that stick frames received from your BLE or USB OTG controller on the goggles' Linux host are forwarded over SPI → nRF52810 → baseband UART using the exact stock hardware path.
- **What stops working:** Because the stock 2.4 GHz wireless stack on the nRF52810 is replaced, **original DJI remotes (FPV RC 3, Motion Controller 3, etc.) will no longer connect** until you restore stock firmware.
- **Goggles video/O4 link is untouched:** The main baseband (video transmission / O4 link) and `/system` partition are never modified.

## Key Features

- **Dual Input (`BLE` / `USB`)**: Switch cleanly between BLE HID (8.75 ms connection interval) and wired USB OTG HID (`/dev/input/event*`) from the top-left `Mode` card. BLE and USB are mutually exclusive; switching to USB shuts down the Bluetooth radio automatically.
- **Per-Controller Channel Profiles**: Channel mappings and directions (`CH1–CH13` + Gimbal Dial, Pause/RTH, Record) are saved independently per controller under `profiles/` (keyed by BLE MAC or USB `VID:PID` + product name).
- **Automatic Aircraft Protocol & Stick Range Detection**: Reads `/cali/sdr/nvram/pigeon_current_type` when relay starts and every 2 seconds to automatically choose Mode 4 (`0x10`, O4/O3 SBUS range `172..992..1812` = `987..1500..2012 us`) or Mode 3 (`0x0c`, Avata 2 / RC3 native range `364..1024..1684`).
- **Low-Latency Event-Driven Relay**: Background `rc_relay` runs at real-time `SCHED_FIFO` priority, wakes immediately on incoming reports, keeps USB frames fresh when sticks are motionless, stops sending immediately on disconnect to trigger flight-controller failsafe/RTH, and reconnects automatically in the background.
- **In-UI Firmware Installer & One-Click Stock Restore**: Bundles the custom `RCBR/2.5` nRF firmware image (`assets/nrf_fw.bin`) with exact version probing (`RCBR/2.5`, stock version e.g. `48.00.00.84`, or `DFU / None`), DUSS `0x1E07` conflict protection, negotiated transfer block sizes, post-reboot `boot_id` version verification, runtime `zv902` hardware lock, and **in-app one-click stock firmware restore** using the goggles' own verified on-device backup (no PC needed, no DJI binaries bundled).
- **Built-In 5-Page User Guide (`? Help`)**: Accessible from the top-right `? Help` pill (press **Up** from the switch row or **Right** past `Channels`), covering quick start, BLE/USB OTG setup & troubleshooting, O4/SBUS mapping, Avata 2/RC3 button behavior, and stock restore.

## USB idle prevention

The G3 and N3 custom builds request that DJI's idle manager keep the goggles awake while the RC Bridge menu is in USB mode, even when waiting for a controller. With **RC takeover** on, the relay keeps its own request active after the menu closes and during USB reconnection. To restore normal idle behavior, turn takeover off and exit the menu or select BLE. This feature leaves the goggles' saved power settings unchanged.

If RC Bridge cannot confirm the request, USB takeover stays off. After updating the mod, restart the goggles to load the new component. If the correct custom radio firmware is already verified, skip flashing.

**Bench check** — With the aircraft off, leave the goggles stationary for at least two minutes with a USB controller connected and the menu open. Repeat with takeover on and the menu closed. Check for `USB idle prevention active`, uninterrupted joystick input and no suspend or USB reconnects. Turn takeover off, exit the menu and check for `USB idle prevention released`. This change has passed simulated tests and still needs verification on both models.

## When Firmware shows `0x1E07 busy`

RC Bridge needs exclusive access to the DUSS `test/diag` address for firmware detection, installation and RC takeover. Look Up and other mods that use the head IMU can keep this address occupied through the TinkerGlass hub. RC Bridge checks the actual socket, so it can also detect conflicts with other apps. It leaves them running.

1. Disable Look Up and any other active IMU consumers, or close the app using the address.
2. Select **Firmware** to retry detection. This step only checks the radio.
3. If you still want to install or update the firmware, select **Firmware** again and review the confirmation dialog.

A busy address tells you nothing about which firmware is installed. If RC Bridge cannot verify ownership of the socket, it shows **Check failed** and stops before sending any radio command.

## Estimated Latency vs. Stock DJI FPV RC 3

Thanks to the event-driven real-time relay (`SCHED_FIFO`, zero polling sleep on incoming reports), **wired USB OTG matches stock DJI FPV RC 3 latency**, while **wireless BLE adds only ~5 ms**:

| Link Mode | Controller → Goggles | Host → nRF (SPI) | nRF → Baseband (UART) | Baseband → Air Unit (O4 RF) | Estimated End-to-End (Typical) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| **Stock DJI FPV RC 3** | ~2–4 ms (2.4 GHz GFSK) | — | ~0.22 ms | ~8–15 ms | **~15 ms** |
| **RC Bridge — USB OTG (Wired)** | ~0.5–1.5 ms (HID) | ~2.0–3.2 ms | ~0.22 ms | ~8–15 ms | **~14.5 ms** (on par with stock) |
| **RC Bridge — BLE (Wireless)** | ~5–9 ms (8.75 ms interval) | ~2.0–3.2 ms | ~0.22 ms | ~8–15 ms | **~20 ms** (+~5 ms vs. stock) |

*(Note: Figures above are analytical engineering estimates based on bus speeds, BLE 8.75 ms connection interval, and 1031-byte 8 MHz SPI framing rather than oscilloscope measurements; actual USB latency also depends on your radio's USB HID polling rate.)*

## Goggles N3 stock backup

The [N3 stock test build](n3/README.md) `0.3.4-n3.3` verified the backup, restored stock radio firmware `48.00.07.47` over the same version and confirmed the running version after reboot. The tester then confirmed that the **DJI Motion Controller worked with a DJI Neo 1** using those goggles.

The N3 backup code recognizes the `zv300` module `1403` update from goggles firmware `01.00.0900`. It checks the complete 88,128-byte `.fw.sig` against the saved package's SHA-256, validates the IM\*H structure and padded payload, then checks radio version `48.00.07.47`, application size (87,512 bytes) and DJI's recorded application MD5. This identifies the known file without authenticating a DJI signing key.

In the standard build, `rc_bridge --backup-stock` searches `/blackbox/upgrade/backup`, `part_a` and `part_b` in order. **It writes to device storage when run on goggles.** On N3 it caches the complete package at `/data/tinkerglass/data/rc_bridge/stock_1403_zv300.fw.sig` and reads it back before reporting success. If the upgrade files are unavailable, it validates the cached copy. Opening the standard UI on N3 performs the same backup check and exits before radio probing, controller setup or RC takeover.

The backup contains the radio application update. It excludes the bootloader, radio settings and pairing data. See the [N3 custom-to-stock test and recovery limits](n3/CUSTOM.md#custom-to-stock-test). The restore instructions below apply to Goggles 3 only.

## Restoring Stock Firmware (Re-enabling Stock DJI Remotes)

If you want to stop using RC Bridge and go back to stock DJI remotes (such as DJI FPV Remote Controller 3 or RC Motion 3), you have two options:

### Option 1: In-App One-Click Restore (No PC, Keeps TinkerGlass)

DJI goggles keep their own signed stock radio module (`*_1403_*.fw.sig`) under `/blackbox/upgrade/` (alternating between `part_a` and `part_b`, with `backup` pointing to the active slot). RC Bridge automatically discovers, verifies (IM\*H v2 header, module `1403`/`GFSK`, unencrypted flag, SHA-256 payload digest, exact size, Cortex-M4 vector table, and a strict hardware-verified raw `.bin` MD5 allowlist — currently Goggles 3 `01.00.1600` / `48.00.00.84` only), and caches a copy under `/data/tinkerglass/data/rc_bridge/` without bundling any DJI binaries.

1. Switch **RC takeover** to **OFF**.
2. Select **Firmware** in the top row and choose **Restore stock DJI radio firmware**.
3. Confirm the prompt and wait ~40–60 seconds without powering off.
4. When **Transfer accepted** appears, **power-cycle the goggles** (full off/on).
5. Reopen RC Bridge and wait for **Firmware verified**. The stock radio should report `48.00.00.84` on this G3 release.

The same check applies to custom installation and updates. RC Bridge records the expected firmware type, exact version and current boot ID under `/data/tinkerglass/data/rc_bridge/firmware.pending`. It checks that the record can be saved before starting a transfer. After a successful transfer, the Firmware tile shows **Reboot** until a new boot. The plugin never reboots the goggles automatically.

After reboot, the radio must report the expected version (`RCBR/2.5` for the bundled image). A missing or mismatched reply keeps verification pending and RC takeover off. Reopen RC Bridge to retry the check. An interrupted or unrecorded transfer cannot be confirmed automatically. Check the log before any further firmware operation. This check compares the reported running version and does not read back the flash.

### Option 2: DJI Assistant 2 Refresh (PC Fallback)

Only needed if no local stock `1403` package is found on the goggles (or if you prefer a full stock DJI refresh with a PC):

1. Power off the goggles completely.
2. **Hold the `BACK` button while powering on** so the goggles boot into the stock DJI UI and stock USB mode (bypassing TinkerGlass).
3. Connect the goggles to your computer via USB and open **DJI Assistant 2 (Consumer Drones Series)**.
4. Select your Goggles 3 and click **Refresh** (or update to a stock firmware version).
5. `RCBR/2.5` implements both the stock `0x69 cmd_id=1` version query and `0x69 cmd_id=7` (`WL_CMD_FW_ENTRY`) ACK + DFU entry sequence, allowing DJI Assistant 2 to recognize module `1403`, enter the nRF52810 bootloader, and restore the original radio firmware alongside the stock goggles system.

## USB OTG Setup & Troubleshooting

- **Recommended EdgeTX / OpenTX setting:** Configure your radio's default **USB Mode** to **`Joystick`** (instead of `Ask`) so replugging a bumped USB-C cable mid-flight recovers control automatically within ~1 second without waiting for an on-radio prompt.
- **USB radio not detected / no response when plugged in?**
  1. Power off the goggles completely.
  2. **Hold `BACK` while powering on** so the goggles boot into the stock DJI UI (skipping TinkerGlass).
  3. Open the goggles' stock USB settings and **turn OTG OFF** (switch USB mode out of OTG/host lock).
  4. Reboot the goggles normally into TinkerGlass, set **Mode = USB** in RC Bridge, and plug in your radio with a **data-capable** USB-C cable.

## RC3 Exclusive Channels (Avata 2 / Neo)

When flying consumer DJI drones (Avata 2, Neo, etc. — automatically detected as Mode 3 `0x0c`), RC3-specific channels **must be learned/mapped to your controller before they work**, and their trigger patterns match the native **DJI FPV Remote Controller 3**:

| Channel | Recommended Radio Input | Native RC3 Behavior |
| :--- | :--- | :--- |
| **CH5** | 3-position switch | Flight mode (**N / S / M**) |
| **CH6** | Momentary button | **Start / Stop motors** — in M mode, **double-press** to arm or stop motors |
| **Pause / RTH** | Momentary button | **Short press**: emergency brake / hover · **Long hold (2 s)**: trigger RTH |
| **Record** | Momentary button | Each **short press** toggles video recording start / stop |
| **Dial** | Wheel or slider | Smooth **gimbal pitch tilt** (stays centered when unmapped) |
| **CH10** | Momentary button | RC3 **C1** custom button (short press) |
| **CH11** | 3-position switch | RC3 **right 3-position switch** (e.g. camera mode) |

## Building & Testing

Run the host-side C unit test suite (requires a sibling `tinkerglass` checkout, or set `TG_PLATFORM_DIR`):

```bash
TG_PLATFORM_DIR=../tinkerglass bash test/run.sh
```

To compare the N3 application byte for byte with a saved image, set `RC_N3_DIR` to a directory containing `zv300_1403_v48.00.07.47_20260113.pro.fw.sig` and `update-payload/zv300_1403_v48.00.07.47_20260113.pro.update-payload.bin`. The host test uses a temporary filesystem, extracts the application in memory, and checks cache failure, corruption, fallback and the N3 restore block. The test reads the originals without changing them.

```bash
RC_N3_DIR="$PWD/../radio n3" TG_PLATFORM_DIR=../tinkerglass bash test/run.sh
```

Optionally set `RC_G3_DIR` to a directory with the G3 `zv902_1403_*.fw.sig` and its matching `update-payload/zv902_1403_*.bin`. This exercises the restore worker against a mock flasher that compares the extracted bytes and MD5. The default tests simulate block negotiation, reboot detection, matching versions and error handling without requiring either DJI package.

Rebuild the nRF firmware image (optional — only when modifying `firmware/`):

```bash
bash firmware/build.sh
```

Pack the standalone TinkerGlass mod archive (from the `tinkerglass` platform checkout):

```bash
./bin/tg.js dev pack --dir=../tinkerglass-mod-rc_bridge
```

## Contributors

- [Jm9798](https://github.com/Jm9798) — Creator & maintainer
- [j4sper-FPV](https://github.com/j4sper-FPV) — DUSS `0x1E07` conflict detection, negotiated radio transfer blocks, post-reboot version verification, and Goggles N3 stock backup & restore verification

## License

AGPL-3.0-or-later.
