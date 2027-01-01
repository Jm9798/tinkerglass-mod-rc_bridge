#!/usr/bin/env bash
# SPDX-License-Identifier: AGPL-3.0-or-later
set -euo pipefail
cd "$(dirname "$0")/.."
tg=$(realpath "${TG_PLATFORM_DIR:?Set TG_PLATFORM_DIR to the TinkerGlass checkout}")
ndk=${ANDROID_NDK_HOME:-/opt/android-ndk}
export ANDROID_NDK_HOME="$ndk"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mod="$work/mod"
mkdir -p "$mod"/{n3,firmware/flasher,src/shared,src/ui,assets} "$work/tg" out
cp LICENSE "$mod/"
cp n3/{target.h,version.h} "$mod/n3/"
cp firmware/flasher/{duss_client,radio_transfer}.h "$mod/firmware/flasher/"
case "$*" in
    "")
        cp n3/mod.json "$mod/"
        cp n3/restore.c "$mod/n3/"
        cp src/shared/{duss_diag.h,platform_guard.h,stock_fw.c,stock_fw.h,nrf_link.h} "$mod/src/shared/"
        cp src/ui/{fw_verify.c,fw_verify.h,instance.h} "$mod/src/ui/"
        ;;
    --custom)
        bash n3/firmware.sh "$work/image"
        cp n3/custom.json "$mod/mod.json"
        cp n3/custom_flash.c "$work/image/n3_image.h" "$mod/n3/"
        cp firmware/rc_commands.h "$mod/firmware/"
        cp firmware/flasher/flash_client.h "$mod/firmware/flasher/"
        cp -a src contract.json "$mod/"
        ;;
    *) echo "Usage: $0 [--custom]" >&2; exit 2 ;;
esac
cp assets/icon.rgba "$mod/assets/"
# Generate platform-specific SDK headers in scratch space, away from G3 builds.
cp -a "$tg"/{bin,host,package.json,tsconfig.json,contract,device,mods} "$work/tg/"
ln -s "$tg/node_modules" "$work/tg/node_modules"
(cd "$work/tg" && node bin/tg.js dev pack --dir="$mod" --platform=zv300)
zip="$work/tg/out/tinkerglass-mod-zv300.zip"
unzip -tq "$zip"
version=$(node -p "require('$mod/mod.json').version")
output="out/rc_bridge-$version-zv300.zip"
"$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/clang" --target=aarch64-linux-android28 \
    -std=gnu11 -D_GNU_SOURCE -Os -Wall -Wextra -Werror n3/probe.c -ldl -o "$work/n3_probe"
cp "$zip" "$output"
if [[ ${1:-} == --custom ]]; then
    mkdir -p out/n3
    cp "$work/image/"{nrf_n3.bin,nrf_n3.elf,n3_image.h} out/n3/
fi
cp "$work/n3_probe" out/
printf 'Built %s and out/n3_probe\n' "$output"
