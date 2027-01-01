# Backups of the ready-made firmware

**Take the firmware from the [latest release](https://github.com/LC-Linkous/esp32-multiband-sdr/releases/latest) if you can.** This folder is for when there is no release yet, or when it is older than the versions here. It holds the last few versions only.

| Version | Date | Tested on a board |
|---|---|---|
| [v0.1.0](v0.1.0) | 31 December 2026 | not yet |

## Which file?

| File | Board |
|---|---|
| `esp32-multiband-sdr-xiao-esp32c6-….bin` | Seeed XIAO ESP32-C6, antenna on the board |
| `esp32-multiband-sdr-xiao-esp32c6-external-antenna-….bin` | Seeed XIAO ESP32-C6, own antenna on the small round connector |
| `esp32-multiband-sdr-esp32c6-….bin` | boards with two USB ports, such as ESP32-C6-DevKitC-1 |

**The XIAO needs its own file.** It has a switch between the chip and its antennas, which is off until the firmware switches it on. With the file for other boards, it receives very little.

Each file goes to address `0x0`. How to flash it: [quick start](../../../README.md#1-flash-the-board).

## Check a file

In the folder of the version:
```sh
sha256sum -c SHA256SUMS.txt        # Linux
shasum -a 256 -c SHA256SUMS.txt    # macOS
```
In PowerShell, compare the output of `Get-FileHash *.bin` with `SHA256SUMS.txt`.

## Add a version

Copy the `.bin` files of the release here, into a folder with the name of the version, and create the sums with `sha256sum *.bin >SHA256SUMS.txt`. Add a line to the table. Keep the last three versions and delete older ones: Git keeps every file in its history, about 3 MB per version.
