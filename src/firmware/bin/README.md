# Backups of the ready-made firmware

**Take the firmware from the [latest release](https://github.com/LC-Linkous/esp32-multiband-sdr/releases/latest) if you can.** This folder is for when there is no release yet, or when it is older than the versions here. It holds the last few versions only.

| Version | Date | Tested on a board |
|---|---|---|
| [v0.7.0](v0.7.0) | 1 January 2027 | not yet. Same source as v0.3.0, only the version differs |
| [v0.6.0](v0.6.0) | 1 January 2027 | yes, XIAO ESP32-C6: connects, receives at 2.4 GHz, with sound. Same source as v0.3.0, only the version differs |
| [v0.5.0](v0.5.0) | 1 January 2027 | yes, XIAO ESP32-C6: connects and receives at 2.4 GHz. Same source as v0.3.0, only the version differs |

Version v0.2.0 is not here any more: it did not connect to the XIAO ESP32-C6.

The same file is for all boards, and goes to address `0x0`. How to flash it: [quick start](../../../README.md#1-flash-the-board).

## Check a file

In the folder of the version:
```sh
sha256sum -c SHA256SUMS.txt        # Linux
shasum -a 256 -c SHA256SUMS.txt    # macOS
```
In PowerShell, compare the output of `Get-FileHash *.bin` with `SHA256SUMS.txt`.

## Add a version

Copy the `.bin` file of the release here, into a folder with the name of the version, and create the sums with `sha256sum *.bin >SHA256SUMS.txt`, or use `scripts/update-local.sh`. Add a line to the table. Keep the last three versions and delete older ones: Git keeps every file in its history, about 1 MB per version.
