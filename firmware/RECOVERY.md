# Firmware Recovery & DFU Safety

`RCBR/2.4` runs on the Goggles 3 Nordic nRF52810 co-processor at flash `0x1000` (above the stock MBR and bootloader).

## DFU Entry Paths

1. **Private DUML Reflash Command (`0x40 / 0xFE`)**: Sent automatically by `rc_flash` before streaming a new image; sets `GPREGRET = 0xB1` and triggers `SYSRESETREQ`.
2. **Stock `0x69` Management Command (`cmd_id = 7`)**: Triggers the same `enter_bootloader()` path for compatibility with stock upgrade flows.
3. **Fault / Exception Vector Handler**: All fault and unused IRQ vectors jump directly to `enter_bootloader()`.
4. **Watchdog & Timer Stall Guard**: 5-second WDT (`WDT_CRV = 163840`, armed only if not already running) plus bounded DMA waits (`SPI_WAIT_LIMIT`) and `TIMER0` stall detection.

## Power-Cycle Requirement

After flashing any nRF firmware image, **power-cycle the goggles** (cold boot / POR). A warm pin reset preserves `GPREGRET = 0xB1`, which keeps the chip in DFU mode until power is removed.

## Verification Before Deploying Firmware Changes

Always run the unit test suite (`bash mods/rc_bridge/test/run.sh`) before flashing modified firmware to verify vector alignment, `0x40/0xFE` and `0x69 cmd=7` DFU entry, malformed frame handling, and stale-input suppression.
