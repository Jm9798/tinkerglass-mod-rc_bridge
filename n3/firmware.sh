#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
# Build the N3 image separately. Never replace the G3 assets.
set -euo pipefail
cd "$(dirname "$0")/.."
dest=${1:-out/n3}
mkdir -p "$dest"
llvm="${ANDROID_NDK_HOME:-/opt/android-ndk}/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$llvm/clang" --target=armv7em-none-eabi -mcpu=cortex-m4 -mthumb -mfloat-abi=soft \
    -nostdlib -ffreestanding -fno-exceptions -Os -Wall -Wextra -Werror \
    -DRC_N3_CUSTOM -Wl,-T,firmware/firmware.ld -Wl,-e,Reset_Handler \
    -o "$dest/nrf_n3.elf" firmware/main.c
"$llvm/llvm-objcopy" -O binary "$dest/nrf_n3.elf" "$dest/nrf_n3.bin"
"$llvm/llvm-size" "$dest/nrf_n3.elf"
python3 n3/embed.py "$dest/nrf_n3.bin" "$dest/n3_image.h"
