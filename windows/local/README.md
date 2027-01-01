# Windows program and flash tool, ready-made

With these files and the firmware in [`src/firmware/bin`](../../src/firmware/bin/README.md), a copy of the repository has everything for Windows: no release, no installation and no connection needed. `windows\flash-board.bat` and `windows\run-sdr.bat` take them from here by themselves.

| File | What | Version | Source |
|---|---|---|---|
| `esptool.exe` | flash tool by Espressif, unmodified. Only needed if `flash-board.bat` fails, as the program writes the firmware itself | v5.7.0 | [espressif/esptool, tag v5.7.0](https://github.com/espressif/esptool/tree/v5.7.0). From `esptool-v5.7.0-windows-amd64.zip` of [this release](https://github.com/espressif/esptool/releases/tag/v5.7.0) |
| `sdr.exe`, `index.html`, `bands.js` | the host program and its page | v0.10.0 | the folder [`src`](../../src) of this repository |
| `VERSION.txt` | the version of these files. The scripts copy them again when it has changed | | |

**Licenses:** `esptool.exe` is GPL-2.0 or later, see `LICENSE-esptool.txt`. The program is [GPL-3.0](../../LICENSE) and contains parts of mingw-w64, see `LICENSE-mingw-w64.txt`.

**Some antivirus programs report `esptool.exe` by mistake.** Espressif mentions this in its [installation guide](https://docs.espressif.com/projects/esptool/en/latest/esp32c6/installation.html). To check the files, compare `Get-FileHash *.exe` with `SHA256SUMS.txt`.

**If you change `src`:** these files stay as they are. Use `scripts\start.bat`, which compiles your version.

To add a new version, see `scripts/update-local.sh`. Replace `esptool.exe` only if necessary: it adds 14 MB to the repository each time.
