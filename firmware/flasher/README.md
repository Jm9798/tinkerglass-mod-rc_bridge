# Fast nRF Flasher (`rc_flash`)

`fast_flash.c` streams an unsigned nRF52810 binary image over a single DUSS connection to `dji_gfsk_agent` (`0x0e03`) using the standard 108-byte block upgrade sequence (`0x07` → `0x0c` → `0x08` → `0x09` → `0x0a` + MD5).

## Usage (on device)

Probe installed firmware:

```sh
rc_flash --probe
```

- Exit `0`: prints `RCBR/x.y` (custom firmware active)
- Exit `2`: prints `Stock` (stock radio firmware active)
- Exit `1`: no response (e.g. bootloader/DFU mode)

Flash an image:

```sh
rc_flash <image.bin> <32-char-md5-hex>
```

Power-cycle the goggles after flashing completes.

## DUSS address check

Both commands check the abstract Unix datagram socket `@/duss/mb/0x1e07` before opening DUSS. After initialization, the helper verifies that it owns the socket before it sends a probe, requests DFU or starts a transfer.

- Exit `3` means the address is busy. Close the conflicting app or disable active IMU mods such as Look Up, then retry the probe.
- Exit `4` means DUSS setup or ownership verification failed.

Both results stop the operation before any radio command is sent.
