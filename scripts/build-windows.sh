#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
#
# Build the ready-made Windows program of a release, on Linux:
#
#	sudo apt install gcc-mingw-w64-x86-64 python3 curl
#	scripts/build-firmware.sh v0.11.0
#	scripts/build-windows.sh v0.11.0
#
# The result is a zip file in the folder build, with everything needed to flash
# the board and to run the program. It requires no installation. To flash, it
# contains the esptool.exe that Espressif publishes, unmodified.

set -e

version=${1-}
if [ $# != 1 ] || ! [[ $version =~ ^v[0-9][0-9A-Za-z.-]*$ ]]; then
	echo "usage: scripts/build-windows.sh VERSION, for example v0.11.0" >&2
	exit 2
fi

root=$(cd "$(dirname "$0")/.." && pwd)
name=esp32-multiband-sdr-windows-$version
dir=$root/build/$name
firmware=esp32-multiband-sdr-esp32c6-$version.bin
notices=/usr/share/doc/mingw-w64-x86-64-dev/copyright

# To change the version, download the file, check it and enter its SHA-256.
esptool=v5.7.0
esptool_sum=c97911246149141eab535b3a6dd5367cd3c16ba17098bce27ac6af780708c9e9
esptool_zip=esptool-$esptool-windows-amd64.zip

if [ ! -f "$root/build/$firmware" ]; then
	echo "build/$firmware is missing, first run:" \
		"scripts/build-firmware.sh $version" >&2
	exit 1
fi

if ! grep -q "^set \"version=$version\"" "$root/windows/setup.bat"; then
	echo "Enter $version in windows/setup.bat as well" >&2
	exit 1
fi

rm -rf "$dir" "$dir.zip"
mkdir -p "$dir"

cd "$root/build"
if [ ! -f "$esptool_zip" ]; then
	curl -fL -o "$esptool_zip" \
		"https://github.com/espressif/esptool/releases/download/$esptool/$esptool_zip"
fi
echo "$esptool_sum  $esptool_zip" | sha256sum -c -
python3 - "$esptool_zip" "$dir" <<'EOF'
import sys
import zipfile

names = {"esptool.exe": "esptool.exe", "LICENSE": "LICENSE-esptool.txt"}
with zipfile.ZipFile(sys.argv[1]) as z:
    for name, to in names.items():
        with open(f"{sys.argv[2]}/{to}", "wb") as f:
            f.write(z.read("esptool-windows-amd64/" + name))
EOF
cp "$firmware" "$dir"
cd "$root"

# Without the time of the build, the same source and compiler give the same file.
x86_64-w64-mingw32-gcc -O2 -Wall -s -Wl,--no-insert-timestamp \
	-D__USE_MINGW_ANSI_STDIO=1 "-DVERSION=\"$version\"" -o "$dir/sdr.exe" src/*.c \
	-static -pthread -lws2_32 -lwinmm -lsetupapi

cp src/index.html src/bands.js "$dir"
# Text files for Windows: CRLF line endings.
sed 's/$/\r/' LICENSE >"$dir/LICENSE.txt"
sed 's/$/\r/' "$notices" >"$dir/LICENSE-mingw-w64.txt"
for script in flash-board.bat run-sdr.bat diagnose.bat register-search.bat; do
	sed 's/\r$//; s/$/\r/' "windows/$script" >"$dir/$script"
done
sed 's/$/\r/' >"$dir/README.txt" <<EOF
esp32-multiband-sdr $version for Windows 10 and 11, 64 bit. Receive only.

1. Unzip the whole folder.
2. Once: connect the board and double-click flash-board.bat. If the board has
   two USB ports, use the one marked USB.
3. Double-click run-sdr.bat. The page opens in your browser. If the board has
   two USB ports, use the one marked USB.

To check the board and write a report to send: diagnose.bat.

Instructions, source code and help:
https://github.com/LC-Linkous/esp32-multiband-sdr

Fork of https://github.com/kbeckmann/esp32-multiband-sdr by Konrad Beckmann.
License: GPL-3.0, see LICENSE.txt. The source of this version has the tag
$version. Contains parts of mingw-w64, see LICENSE-mingw-w64.txt.

esptool.exe is only needed if flash-board.bat fails. It is a separate program by Espressif, version $esptool, unmodified.
License: GPL-2.0 or later, see LICENSE-esptool.txt. Its source:
https://github.com/espressif/esptool/tree/$esptool
EOF

cd "$root/build"
python3 - "$name" <<'EOF'
import os
import sys
import zipfile

name = sys.argv[1]
with zipfile.ZipFile(name + ".zip", "w") as z:
    for f in sorted(os.listdir(name)):
        # A fixed date, see above.
        info = zipfile.ZipInfo(f"{name}/{f}", (2026, 1, 1, 0, 0, 0))
        info.compress_type = zipfile.ZIP_DEFLATED
        with open(f"{name}/{f}", "rb") as data:
            z.writestr(info, data.read())
EOF
sha256sum esp32-multiband-sdr-*-"$version".* >SHA256SUMS.txt
echo "build/$name.zip"
cat SHA256SUMS.txt
