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
mkdir -p "$work/mock/bin" "$work/mock/assets"
printf 'test' > "$work/mock/assets/nrf_fw.bin"
printf '%032d' 0 > "$work/mock/assets/nrf_fw.bin.md5"
cat > "$work/mock/bin/rc_flash" <<'SH'
#!/bin/sh
if [ "$1" = --probe ]; then
    printf '%s\n' "$MOCK_REPLY"
    case "$MOCK_REPLY" in
        Stock*) exit 2 ;;
        RCBR/*) exit 0 ;;
        *) exit 1 ;;
    esac
fi
if [ "${RC_G3_DIR:-}" ] && [ "${1##*/}" = stock_1403.bin ]; then
    cmp "$1" "$RC_G3_DIR"/update-payload/zv902_1403_*.bin || exit 1
    [ "$2" = 2c227b4b35c0cbba261ce7ea2de0afd1 ] || exit 1
fi
exit "${MOCK_TRANSFER_EXIT:-0}"
SH
chmod +x "$work/mock/bin/rc_flash"
"$cc" "${flags[@]}" test/fw_verify.c src/ui/{jobs,fw_verify}.c src/shared/*.c "$common" \
    "${libs[@]}" -o "$work/mock/bin/fw_verify"
if [ "${RC_G3_DIR:-}" ]; then
    mkdir -p "$work/verify-root/blackbox/upgrade/part_a"
    cp "$RC_G3_DIR"/zv902_1403_*.fw.sig "$work/verify-root/blackbox/upgrade/part_a/"
fi
TG_ROOT="$work/verify-root" "$work/mock/bin/fw_verify"
"$cc" "${flags[@]}" -Isrc/ui test/n3.c src/ui/fw_verify.c src/shared/stock_fw.c "$common" \
    "${libs[@]}" -o "$work/n3"
TG_ROOT="$work/n3-empty" "$work/n3"
if [ "${RC_N3_DIR:-}" ]; then
    mkdir -p "$work/n3-root/blackbox/upgrade/part_b"
    cp "$RC_N3_DIR"/zv300_1403_*.fw.sig "$work/n3-root/blackbox/upgrade/part_b/"
    TG_ROOT="$work/n3-root" "$work/n3" "$RC_N3_DIR"/update-payload/zv300_1403_*.bin
fi
"$cc" "${flags[@]}" src/relay/*.c src/shared/*.c "$common" "${libs[@]}" -o "$work/rc_relay"
"$cc" "${flags[@]}" test/relay_ui.c src/ui/{relay_client,jobs,fw_verify,views}.c src/shared/*.c \
    "$tg/device/lib/ui/"{ui,draw}.c "$common" "${libs[@]}" -lm -o "$work/relay_ui"
for t in firmware flasher; do
    "$cc" "${flags[@]}" "test/$t.c" "${libs[@]}" -o "$work/$t"
done
for t in firmware flasher codec nrf_link sender stock_fw relay_ui; do "$work/$t"; done

for model in zv902 zv300; do
    usb=("${flags[@]}" -Wl,--wrap=rc_adopt_usb,--wrap=rc_usb_connect -Isrc/ui)
    if [ "$model" = zv300 ]; then usb+=(-DRC_N3_CUSTOM); fi
    mkdir "$temp/$model"
    "$cc" "${usb[@]}" src/relay/*.c test/usb_relay_mock.c src/shared/*.c "$common" "${libs[@]}" \
        -Wl,--wrap=rc_nrf_link_open,--wrap=rc_nrf_link_probe,--wrap=rc_nrf_link_signal,--wrap=rc_nrf_link_send,--wrap=rc_nrf_link_keepalive \
        -o "$temp/$model/rc_relay"
    "$cc" "${usb[@]}" -rdynamic test/usb_idle.c test/usb_relay_mock.c src/power/usb_idle.c \
        src/ui/{relay_client,jobs,fw_verify,views}.c src/shared/*.c "$tg/device/lib/ui/"{ui,draw}.c \
        "$common" "${libs[@]}" -lm -o "$temp/$model/usb_idle"
    TG_ROOT="$temp/$model/root" RC_TEST_DEVICE_PROP="e3t_$model" "$temp/$model/usb_idle"
done

for t in firmware nrf_link sender; do
    "$cc" "${flags[@]}" -DRC_N3_CUSTOM "test/$t.c" "${libs[@]}" -o "$work/n3_$t"
    RC_TEST_DEVICE_PROP=e3t_zv300 "$work/n3_$t"
done
if [ "${RC_N3_DIR:-}" ] && [ -x "${ANDROID_NDK_HOME:-/opt/android-ndk}/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" ]; then
    bash n3/firmware.sh "$temp/custom"
    "$cc" "${flags[@]}" -DRC_N3_CUSTOM -Isrc/ui -I"$temp/custom" test/n3_custom.c \
        src/ui/{jobs,fw_verify}.c src/shared/*.c "$common" "${libs[@]}" -o "$temp/custom/rc_flash"
    mkdir -p "$temp/custom-root/blackbox/upgrade/part_b"
    cp "$RC_N3_DIR"/zv300_1403_*.fw.sig "$temp/custom-root/blackbox/upgrade/part_b/"
    raw=("$RC_N3_DIR"/update-payload/zv300_1403_*.bin)
    TG_ROOT="$temp/custom-root" N3_RAW="${raw[0]}" "$temp/custom/rc_flash"
    "$cc" "${flags[@]}" -DRC_N3_CUSTOM test/n3_ui.c src/ui/{relay_client,jobs,fw_verify,views}.c \
        src/shared/*.c "$tg/device/lib/ui/"{ui,draw}.c "$common" "${libs[@]}" -lm -o "$temp/custom/n3_ui"
    mkdir -p "$temp/ui-root/blackbox/upgrade/part_b"
    cp "$RC_N3_DIR"/zv300_1403_*.fw.sig "$temp/ui-root/blackbox/upgrade/part_b/"
    TG_ROOT="$temp/ui-root" TG_UI_FONTS="$tg/device/lib/ui/font" N3_RAW="${raw[0]}" "$temp/custom/n3_ui"
else
    echo "Skipping N3 custom transfer test (requires RC_N3_DIR and Android NDK)"
fi
