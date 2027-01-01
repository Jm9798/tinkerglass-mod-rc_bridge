# Fast nRF Flasher (`rc_flash`)

`fast_flash.c` transfers an nRF52810 application over one DUSS connection to `dji_gfsk_agent` (`0x0e03`). It reads the little-endian 16-bit block size following the status byte in the V1 `0x08` reply. A missing, truncated, zero or unsupported size stops the transfer before the first data block. The supported range is 1–108 bytes. Only the last block can be shorter than the negotiated size.

## Usage (on device)

Probe the running firmware with

```sh
rc_flash --probe
```

- Exit `0` prints the custom version, such as `RCBR/2.5`.
- Exit `2` prints the stock version, such as `Stock 48.00.00.84`.
- Exit `1` indicates no valid response.

The transfer command is

```sh
rc_flash <image.bin> <32-char-md5-hex>
```

Exit `0` means the loader acknowledged the transfer. Power-cycle the goggles and compare the probe result with the intended version. The RC Bridge UI tracks this automatically for transfers it starts when you reopen the app after the power cycle. Standalone transfers require a manual version check.

## DUSS address check

Both commands check the abstract Unix datagram socket `@/duss/mb/0x1e07` before opening DUSS. After initialization, the helper verifies that it owns the socket before it sends a probe, requests DFU or starts a transfer.

- Exit `3` means the address is busy. Close the conflicting app or disable active IMU mods such as Look Up, then retry the probe.
- Exit `4` means DUSS setup or ownership verification failed.

Both results stop the operation before any radio command is sent.
