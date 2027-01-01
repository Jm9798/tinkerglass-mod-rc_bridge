# RC Bridge N3 Lab

**Experimental, 1 January 2027.** This port targets Goggles N3 `e3t_zv300`, firmware `01.00.0900`, Android build `29024`, with DJI GFSK radio `48.00.07.47`.

**The custom image replaces the stock radio application. DJI remotes will stop working. If the radio cannot communicate after installation, in-app recovery may be impossible.**

## Custom-to-stock test

On 1 January 2027, the tester reported a **successful return to stock firmware on one N3** and confirmed that the **DJI Motion Controller worked again**. This followed installation and verification of `RCBR/2.5-N3` with `0.4.1-n3.1` and USB control of a DJI Neo 1 using a RadioMaster TX15. Bluetooth failed to start.

This result is separate from the [same-version stock restore](README.md) on 31 December. The controller check confirms that stock control returned. The report does not identify which restore method was used or whether re-pairing was needed.

## USB and Bluetooth

During the USB test, the idle timeout put the goggles into deep sleep and stopped both USB and radio SPI. Before arming, the relay logged 4.77 seconds between controller loss and reconnection with takeover enabled. Version `0.4.1-n3.2` adds [USB idle prevention and a bench check](../README.md#usb-idle-prevention). This mod update still needs a hardware test. An N3 already running `RCBR/2.5-N3` needs no radio reflash.

**Use USB on N3.** The [G3 Bluetooth setup](../contract.json) uses a UWE5622 adapter separate from the Nordic RC radio. The N3 had generic Linux Bluetooth tools, but the live device tree disabled the SDIO controller and neither `/dev/ttyBT0` nor `hci0` was present. The firmware indexes checked contained `uwe5622_bsp_sdio.ko` and `sprdbt_tty.ko` in all nine G3 releases and none of eight N3 releases.

**Working hypothesis** — DJI may have omitted the adapter on N3 or left it disabled at the board level. The [Bluetooth check](../src/shared/ble_radio.c) reports several failures as a permissions error. Changing permissions alone would leave the missing drivers unresolved. A board inspection would help distinguish missing hardware from a disabled adapter.

## What changed

| Component | N3 implementation |
|---|---|
| Firmware | `RCBR/2.5-N3` private probe and `01.00.00.03` management version. The G3 binary retains its own identity. |
| Memory | Vector table at `0x1000`, initial SP `0x20006000` as in the saved N3 image. The linker stops before `0x23000`. |
| SPI | SCK P0.09, MOSI P0.06, MISO P0.05, CS P0.10. Mode 0 at 8 MHz. The SCK and MOSI outputs use the stock S0H1 drive setting. |
| Baseband | UARTE0 TX P0.12, RX P0.14 at 921600 baud. A fresh 13-byte input produces one 20-byte UART frame. |
| Relay | USB HID input tested with the TX15. Each new radio connection must answer the exact N3 private probe before any control frame can be sent. |
| Installation | Separate N3 helper with a build-time embedded image and SHA-256 check. It accepts no user-supplied image path or digest. |

Both saved DJI applications request a 1,031-byte SPI frame. The [Nordic SPIM reference](https://docs.nordicsemi.com/r/bundle/ps_nrf52810/page/spim.html) lists a 1,023-byte maximum per EasyDMA count. The N3 build uses two transfers of 1,020 and 11 bytes, with word-aligned pointers and CS held low across both. It discards incomplete frames and requests the loader after 32 consecutive transfer failures. The [GPIO reference](https://docs.nordicsemi.com/r/bundle/ps_nrf52810/page/gpio.html) describes the drive settings. The chip identity and the peer's tolerance for the pause between segments still need hardware verification.

## Build and test locally

Run from the repository root on Linux with Python 3, the Android NDK and a TinkerGlass checkout with its dependencies installed.

```sh
export TG_PLATFORM_DIR=/path/to/tinkerglass
export ANDROID_NDK_HOME=/opt/android-ndk
bash n3/build.sh --custom
RC_N3_DIR="../radio n3" RC_G3_DIR="../radio g3" bash test/run.sh
```

The build produces `out/rc_bridge-0.4.1-n3.2-zv300.zip` and the Cortex-M4 image and ELF under `out/n3/`. The N3 image is compiled into the ZIP's `rc_flash` executable. No DJI radio package is distributed. Running `bash n3/build.sh` without the flag still produces the stock-only app. Both packages use the same mod ID and replace each other when installed.

The host tests simulate the SPI registers, stale input, private and management probes, DUSS conflicts, backup corruption, wrong models, an interrupted transfer and boot changes. The full install and recovery tests need the NDK and the saved N3 package and application described in the [stock test notes](README.md). Look for both `N3 custom mock install` and `N3 UI confirmations` in the output. The UI test exercises cancellation, the takeover lock and both confirmations using a simulated radio. The tests never open the hardware radio.

## Verification and recovery boundaries

1. **First check** — With the aircraft off and takeover disabled, the Firmware tile should report `48.00.07.47` on a stock N3. The backup dialog and radio transfer have separate confirmations. Cancel before installation to check the interface without changing the radio.
2. **Custom transfer** — The helper requires the exact N3 build, exclusive DUSS ownership, a verified cached DJI package and a fresh matching stock reply. It records an attempt before entering the loader. Only a final acknowledgement marks the transfer accepted.
3. **After a power cycle** — A changed boot ID and an exact `RCBR/2.5-N3` reply are required for confirmation. A management version alone cannot authorize control. Check input mapping with takeover off. Aircraft response to link loss remains unverified.
4. **Stock recovery** — The custom package's Firmware action offers stock restoration when the private N3 probe succeeds. If the private route fails after a recorded custom transfer and a new boot, the helper can also attempt restoration through the N3 management reply `01.00.00.03` and command 7. Both paths use the verified stock cache. A new boot and a live `48.00.07.47` reply are required for confirmation.
5. **Stop conditions** — A silent radio, unconfirmed transfer, unexpected model or corrupted backup blocks further writes. Preserve the logs and backup. A matching version does not prove a byte-for-byte flash readback.
