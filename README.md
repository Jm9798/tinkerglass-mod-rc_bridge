# RC Bridge

> **WARNING — EXPERIMENTAL SOFTWARE, READ BEFORE USE**
>
> - **Experimental / Testing Stage:** This project is still in **alpha / experimental testing**. Do **not** install or flash it unless you fully understand and accept the risk of damaging your goggles.
> - **Risk of bricking the radio chip (stock remotes unusable):** This mod flashes custom firmware (`RCBR/2.5`) onto the goggles' on-board **Nordic nRF52810** 2.4 GHz RC co-processor. A firmware bug, power loss, mismatched hardware, or an incompatible goggles firmware version can **brick the radio chip or lock it out of DFU mode**, leaving **stock DJI remotes (DJI FPV Remote Controller 3, RC Motion 3, etc.) permanently unusable** unless the chip is physically recovered via SWD or repaired by DJI.
> - **Stock DJI remotes will stop working:** Even when everything works normally, while the custom nRF firmware is installed, **stock DJI remotes cannot connect to the goggles**. To use a stock DJI remote again, you must restore stock goggles firmware via **DJI Assistant 2** (see [Restoring Stock Firmware](#restoring-stock-firmware) below; note that `RCBR/2.5` end-to-end DJI Assistant 2 restore is still undergoing hardware verification).
> - **Verified platform:** Tested only on **DJI Goggles 3 (`zv902`) firmware `01.00.1600`**. Do not flash on untested hardware or firmware versions.
> - **Tested aircraft:** Verified on **DJI O4 Air Unit (standard / Lite)**, **DJI O4 Air Unit Pro**, and **DJI Avata 2**. Other aircraft and air units (O3 Air Unit, Neo, etc.) have not been tested yet, though they should work in theory.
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
- **In-UI Firmware Installer**: Bundles the custom `RCBR/2.5` nRF firmware image (`assets/nrf_fw.bin`) with probe detection (`RCBR/2.5`, `Stock fw`, or `DFU / None`) and dual DFU recovery triggers.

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

## Restoring Stock Firmware (Re-enabling Stock DJI Remotes)

If you want to stop using RC Bridge and go back to stock DJI remotes (such as DJI FPV Remote Controller 3 or RC Motion 3), you must **reflash/refresh the goggles' stock system firmware**:

1. Power off the goggles completely.
2. **Hold the `BACK` button while powering on** so the goggles boot into the stock DJI UI and stock USB mode (bypassing TinkerGlass).
3. Connect the goggles to your computer via USB and open **DJI Assistant 2 (Consumer Drones Series)**.
4. Select your Goggles 3 and click **Refresh** (or update to a stock firmware version).
5. `RCBR/2.5` implements both the stock `0x69 cmd_id=1` version query and `0x69 cmd_id=7` (`WL_CMD_FW_ENTRY`) ACK + DFU entry sequence, allowing DJI Assistant 2 to recognize module `1403`, enter the nRF52810 bootloader, and restore the original radio firmware alongside the stock goggles system.

*(Note: After flashing `RCBR/2.5` for the first time, always power-cycle the goggles once so the nRF52810 exits DFU mode and boots the newly flashed image.)*

## USB OTG Tip

Configure your EdgeTX / OpenTX radio's default **USB Mode** to **`Joystick`** (instead of `Ask`) so replugging a bumped USB-C cable mid-flight recovers control automatically within ~1 second without waiting for an on-radio prompt.

## Building & Testing

Run the host-side C unit test suite (requires a sibling `tinkerglass` checkout, or set `TG_PLATFORM_DIR`):

```bash
TG_PLATFORM_DIR=../tinkerglass bash test/run.sh
```

Rebuild the nRF firmware image (optional — only when modifying `firmware/`):

```bash
bash firmware/build.sh
```

Pack the standalone TinkerGlass mod archive (from the `tinkerglass` platform checkout):

```bash
./bin/tg.js dev pack --dir=../tinkerglass-mod-rc_bridge
```

## License

AGPL-3.0-or-later.
