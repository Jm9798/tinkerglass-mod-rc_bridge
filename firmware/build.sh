#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
#
# Build the rc_bridge nRF firmware (Cortex-M4, no FPU) into out/nrf_fw.bin
# and copy it into ../assets/nrf_fw.bin(.md5).
#
# Requires docker with the rc-channels-ndk:r30 image (linux/amd64).
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
IMAGE="rc-channels-ndk:r30"
NDK_BIN="/opt/android-ndk-r30/toolchains/llvm/prebuilt/linux-x86_64/bin"

docker run --rm --network none --platform linux/amd64 -v "$DIR":/work -w /work --entrypoint bash "$IMAGE" -euc '
  export PATH="'"$NDK_BIN"':$PATH"
  mkdir -p out
  clang --target=armv7em-none-eabi -mcpu=cortex-m4 -mthumb -mfloat-abi=soft \
        -nostdlib -ffreestanding -fno-exceptions -Os \
        -Wall -Wextra -Werror \
        -Wl,-T,firmware.ld -Wl,-e,Reset_Handler \
        -o out/nrf_fw.elf main.c
  llvm-objcopy -O binary out/nrf_fw.elf out/nrf_fw.bin
  llvm-size out/nrf_fw.elf || true
'

BIN="$DIR/out/nrf_fw.bin"
if command -v md5sum >/dev/null 2>&1; then
    MD5="$(md5sum "$BIN" | cut -d" " -f1)"
else
    MD5="$(md5 -q "$BIN")"
fi
printf '%s' "$MD5" > "$BIN.md5"

SIZE="$(wc -c < "$BIN" | tr -d ' ')"
echo "----------------------------------------------------------------"
echo "nrf_fw.bin  size=$SIZE bytes  md5=$MD5"
SP="$(od -An -tx4 -N4 "$BIN" | tr -d ' ')"
RESET="$(od -An -tx4 -j4 -N4 "$BIN" | tr -d ' ')"
echo "vector[0] initial SP   = 0x$SP   (expect 20005678)"
echo "vector[1] reset vector = 0x$RESET (expect odd => thumb)"
echo "----------------------------------------------------------------"

if [[ "$SP" != 20005678 || "$SIZE" -gt 139264 || "$SIZE" -le 192 ]] ||
   (( SIZE % 4 != 0 || (16#$RESET & 1) == 0 || 16#$RESET < 0x10c1 || 16#$RESET >= 0x1000 + SIZE )); then
    echo "Invalid image size or vectors" >&2
    exit 1
fi
ASSETS="$DIR/../assets"
cp "$BIN" "$ASSETS/nrf_fw.bin"
cp "$BIN.md5" "$ASSETS/nrf_fw.bin.md5"
