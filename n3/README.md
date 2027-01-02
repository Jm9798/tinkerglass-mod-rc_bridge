# Goggles N3 stock radio restore

This page covers the stock-only package. The separate [N3 custom firmware port](CUSTOM.md) includes its own recovery path. The stock-only package requires a running stock radio and cannot restore a custom installation.

**The same-version stock restore passed on one Goggles N3.** After reboot, the tester confirmed that the DJI Motion Controller worked with a DJI Neo 1 using the restored goggles.

| Test on 31 December 2026 | Result |
|---|---|
| Goggles | DJI Goggles N3 (`zv300`), firmware `01.00.0900`, Android build `29024` |
| Test build | RC Bridge `0.3.4-n3.3` |
| Radio | Module `1403`, hardware ID `zv300 gfsk v00` |
| Stock backup | 88,128-byte DJI package matched the original by SHA-256 |
| Restore | The radio acknowledged the 87,512-byte application transfer and final completion request. |
| Version before and after reboot | Both RC Bridge and DJI reported `48.00.07.47`. |
| Controller check after restore | The tester confirmed Motion Controller operation with the DJI Neo 1. |

This experimental target requires an N3 already running stock radio version `48.00.07.47`. It cannot recover a silent radio, a radio in DFU, or a radio running custom firmware. An interrupted or incompatible transfer could leave the radio unusable.

## Live findings on 31 December 2026

The connected N3 reported Android build `29024`. The package in `/blackbox/upgrade/part_b` matched the saved 88,128-byte DJI file by SHA-256. A direct USB DUML version query to GFSK (`0x6e`, command `00/01`) returned this 31-byte payload.

```text
00007a76333030206766736b207630300000000000002f0700300000000000
```

The hardware field reads `zv300 gfsk v00`. Bytes 22 through 25 are `2f 07 00 30`, which decode to `48.00.07.47`. DJI's own upgrade log agreed. The temporary ADB helper stopped at DUSS client initialization with `-1001` before sending the command. The exact cause is unresolved. The helper was removed.

The installed `0.3.4-n3.1` build opened DUSS twice and logged `No valid N3 get_version reply` both times. On N3 build 29024, `duss_event_send_sync_v2` checks the input buffer against payload length plus the 20-byte header, then returns only the payload length on success. The original check counted the header again and rejected any such reply. The earlier mock incorrectly returned a full frame length. The N3 test now uses payload lengths for the version response and every acknowledgement.

### How the restore was verified

With the corrected length check, both pre-transfer queries reported `zv300 gfsk v00` on `48.00.07.47` with 31 payload bytes. The following SHA-256 checks matched.

| Files compared | SHA-256 |
|---|---|
| Installed `0.3.4-n3.3` executable and local rebuild | `b9750d2f50a0b6138c95ae2fb292dbeffb8d50dc93df0bb11b09396df5440f7d` |
| Cached backup, original DJI package and saved local copy | `81091ef1623da8765c3e4f79b26adb0c88d9aac1c341ae9b8ecffe358f754be0` |

After reboot, TinkerGlass logged `Verified stock radio version 48.00.07.47 after reboot.` This requires an acknowledged transfer, a changed boot ID and a matching live version. The pending record cleared. DJI's own startup log independently reported the same hardware and version. The goggles clock moved backwards at reboot, so log order and the boot ID check establish the sequence.

The controller check adds functional evidence to the version checks. The test did not establish whether the original pairing survived without re-pairing. Flash contents were not read back.

On 1 January 2027, the tester separately reported a [successful return from custom firmware to stock](CUSTOM.md#custom-to-stock-test) and confirmed that the DJI Motion Controller worked again.

## Local build and tests

Run from the repository root with a TinkerGlass checkout and its dependencies installed. The build script defaults to the Linux Android NDK in `/opt/android-ndk`. Override this with `ANDROID_NDK_HOME`.

```sh
export TG_PLATFORM_DIR=/path/to/tinkerglass
bash n3/build.sh
RC_N3_DIR="../radio n3" RC_G3_DIR="../radio g3" bash test/run.sh
```

The ZIP in `out/` uses the existing `rc_bridge` mod ID. Its only installed files are the N3 app and icon. The separate `out/n3_probe` executable contains only the version check. Neither command above installs anything on goggles.

The mock transport checks every application byte against the saved payload, all 811 blocks at the logged 108-byte block size, the completion digest, cancellation, failure handling and the boot change. The final block contains 32 bytes. Without the optional firmware directories the suite still tests the refusal paths.

## Restore limits

The app requires a matching live radio and exact stock package. Backup and restore have separate confirmations, both defaulting to cancellation. The app reads the verified cache again and repeats the version check before requesting a transfer. The 87,512-byte application excludes the bootloader, pairing data and settings. The package check pins a known file by hash and does not authenticate a signing key.

A final acknowledgement leaves verification pending until a different boot. Reopening the app then checks the running stock version. A matching version alone cannot prove that flash was rewritten. An incomplete transfer record blocks another attempt.
