#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
set -euo pipefail
cd "$(dirname "$0")/.."
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
export TG_ROOT="$temp/root"
work="$temp/bin"
mkdir "$work" "$temp/assets"
cp assets/nrf_fw.bin assets/nrf_fw.bin.md5 "$temp/assets/"
tg=${TG_PLATFORM_DIR:-../..}
if [ ! -d "$tg/device/runtime/common" ] && [ -d "../tinkerglass/device/runtime/common" ]; then
    tg="../tinkerglass"
fi
cc=${CC:-cc}
flags=(-std=gnu11 -D_GNU_SOURCE -DTG_HOST -I"$tg/device/runtime/common" -I"$tg/device/sdk"
       -I"$tg/device/lib/ui" -Igen -Isrc/shared -Isrc/relay -ffunction-sections -fdata-sections)
libs=(-Wl,--gc-sections -ldl -pthread)
common="$tg/device/runtime/common/tgc.c"
"$cc" "${flags[@]}" test/codec.c src/shared/{channels,s2_codec}.c -o "$work/codec"
"$cc" "${flags[@]}" test/nrf_link.c "${libs[@]}" -o "$work/nrf_link"
"$cc" "${flags[@]}" test/sender.c "${libs[@]}" -o "$work/sender"
"$cc" "${flags[@]}" test/stock_fw.c src/shared/stock_fw.c "$common" "${libs[@]}" -o "$work/stock_fw"
"$cc" "${flags[@]}" firmware/flasher/fast_flash.c "${libs[@]}" -o "$work/rc_flash"
"$cc" "${flags[@]}" src/relay/*.c src/shared/*.c "$common" "${libs[@]}" -o "$work/rc_relay"
"$cc" "${flags[@]}" test/relay_ui.c src/ui/{relay_client,jobs,views}.c src/shared/*.c \
    "$tg/device/lib/ui/"{ui,draw}.c "$common" "${libs[@]}" -lm -o "$work/relay_ui"
for t in firmware flasher; do
    "$cc" "${flags[@]}" "test/$t.c" "${libs[@]}" -o "$work/$t"
done
for t in firmware flasher codec nrf_link sender stock_fw relay_ui; do "$work/$t"; done
