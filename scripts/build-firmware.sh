#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
#
# Build the ready-made firmware file of a release, on macOS and Linux:
#
#	scripts/build-firmware.sh v0.10.0
#
# The result is one file for all boards, for address 0x0, and its SHA-256, in
# the folder build.
# The same source and version of ESP-IDF give the same file, byte for byte.
# To build and flash your own board, use flash.sh instead.

set -e

version=${1-}
if [ $# != 1 ] || ! [[ $version =~ ^v[0-9][0-9A-Za-z.-]*$ ]] ||
	[ ${#version} -gt 31 ]; then
	echo "usage: scripts/build-firmware.sh VERSION, for example v0.10.0" >&2
	exit 2
fi

root=$(cd "$(dirname "$0")/.." && pwd)
idf=${IDF_PATH:-$HOME/esp/esp-idf}
out=$root/build
work=$out/firmware
name=esp32-multiband-sdr-esp32c6-$version.bin

if ! command -v idf.py >/dev/null; then
	if [ ! -f "$idf/export.sh" ]; then
		echo "ESP-IDF not found in $idf. Install it there or set" \
			"IDF_PATH, see docs/firmware-install.md" >&2
		exit 1
	fi
	. "$idf/export.sh" >/dev/null
fi

rm -rf "$work"
mkdir -p "$work"
# No time and no path of this computer in the file.
echo "CONFIG_APP_REPRODUCIBLE_BUILD=y" >"$work/release.defaults"

cd "$root/src/firmware"
idf.py -B "$work" -DSDKCONFIG="$work/sdkconfig" \
	-DSDKCONFIG_DEFAULTS="sdkconfig.defaults;$work/release.defaults" \
	-DPROJECT_VER="$version" build

cd "$work"
python -m esptool --chip esp32c6 merge-bin -o "$out/$name" @flash_args

# Together with the files of build-windows.sh, if there are any.
cd "$out"
if command -v sha256sum >/dev/null; then
	sha256sum esp32-multiband-sdr-*-"$version".* >SHA256SUMS.txt
else
	shasum -a 256 esp32-multiband-sdr-*-"$version".* >SHA256SUMS.txt
fi
echo
echo "build/$name, for address 0x0"
cat SHA256SUMS.txt
