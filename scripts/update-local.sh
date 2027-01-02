#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
#
# Copy a version from the folder build into the repository, so that it can be
# used without a release:
#
#	scripts/build-firmware.sh v0.12.0
#	scripts/build-windows.sh v0.12.0
#	scripts/update-local.sh v0.12.0
#
# windows/local: program and flash tool. src/firmware/bin: firmware. Older
# versions of the firmware stay.

set -e

version=${1-}
root=$(cd "$(dirname "$0")/.." && pwd)
from=$root/build/esp32-multiband-sdr-windows-$version
firmware=esp32-multiband-sdr-esp32c6-$version.bin

if [ $# != 1 ] || [ ! -f "$from/sdr.exe" ] || [ ! -f "$from/$firmware" ]; then
	echo "usage: scripts/update-local.sh VERSION, after build-firmware.sh" \
		"and build-windows.sh" >&2
	exit 2
fi

to=$root/windows/local
mkdir -p "$to"
for file in sdr.exe index.html bands.js LICENSE-mingw-w64.txt esptool.exe \
	LICENSE-esptool.txt; do
	cp "$from/$file" "$to"
	chmod 644 "$to/$file"
done
(cd "$to" && sha256sum -- *.exe >SHA256SUMS.txt)

echo "$version" >"$to/VERSION.txt"

to=$root/src/firmware/bin/$version
mkdir -p "$to"
cp "$from/$firmware" "$to"
(cd "$to" && sha256sum -- *.bin >SHA256SUMS.txt)

echo "Updated. Enter $version in windows/setup.bat, windows/local/README.md and"
echo "src/firmware/bin/README.md as well. The text of the release is"
echo "docs/releases/$version.md."
