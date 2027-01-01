# esp32-multiband-sdr

Turn an unmodified ESP32-C6 board into a software-defined radio. No soldering and no extra parts: new firmware, a USB cable and a web page.
It tunes from 363 to 7321 MHz, with gaps. **Receive only.**

<img src="media/original/tuner.png" width="100%" alt="The web page: receiver controls on the left, spectrum and waterfall of the 2.4 GHz band on the right">

**[What you can receive](#what-you-can-receive)** · **[What you need](#what-you-need)** · **[Quick start](#quick-start)** · **[How it works](#how-it-works)** · **[About this fork](#about-this-fork)** · **[Documentation](#documentation)**

> **Status:** early. The original was used on macOS with one board. The changes in this fork have only been tested with a simulated board
> so far, see [Tested](docs/firmware-install.md#tested). Reports are welcome.

## What you can receive

| | Where | Tried with |
|---|---|---|
| Voice and tones: AM, FM, NFM, SSB, CW | any range [below](#how-it-works) | real signals (NFM) |
| DMR calls and text messages | 70 cm band | real signals |
| Wi-Fi networks and frames | 2.4 and 5 GHz | real signals |
| Bluetooth LE devices | 2.4 GHz | real signals |
| APRS, POCSAG pagers, unknown FSK signals | 363-492 MHz | generated signals only |
| Aircraft (ADS-B) | 1090 MHz | generated signals only |
| Drones (Remote ID) | 2.4 GHz | generated signals only |

You can also sweep whole bands, record and replay, and use the board with gqrx or SDR++ through `rtl_tcp`.

**What to expect:** you hear 100 kHz at a time, so no broadcast FM or video. The antenna is made for 2.4 GHz. On other bands, expect strong
or nearby signals only.

## What you need

| Qty | Part | Notes |
|---:|---|---|
| 1 | ESP32-C6 board | see [Boards](#boards) |
| 2 | USB cable, USB-C on the board's side | must carry data, some cables only charge. One is enough if you move it to the other port after flashing |
| 1 | computer with Windows, macOS or Linux | several GB of free disk space for the tools |

No soldering and no other parts. An antenna is only needed for boards with an antenna connector.

### Boards

A board fits if it has an **ESP32-C6**, **two USB ports** (UART and native USB) and at least **4 MB of flash**. Other ESP32 chips do not
work: the firmware uses undocumented registers of the C6.

| Board | Flash | Antenna | Status |
|---|---:|---|---|
| [ESP32-C6-DevKitC-1](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32c6/esp32-c6-devkitc-1/user_guide.html) | 8 MB | on the board. The version with the module WROOM-1U has a connector instead | should work, not tested yet |
| [ESP32-C6-DevKitM-1](https://documentation.espressif.com/esp-dev-kits/en/latest/esp32c6/esp32-c6-devkitm-1/index.html) | 4 MB | on the board | should work, not tested yet |

The original project was developed with one ESP32-C6 board (chip revision v0.2), but does not name the model. Does yours work?
[Tell us](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new/choose), and we'll add it here.

## Quick start

**Connect both USB ports.** The one marked **UART** is for flashing, the one marked **USB** is for receiving. Flashing replaces what was on the board, and you only do it once.

Go to your system: **[Windows](#windows)** · **[macOS](#macos)** · **[Linux](#linux)**. The [installation guide](docs/firmware-install.md) explains every step in detail.

### Windows
Windows 10 or 11, 64 bit, no WSL needed. **Suggested: do everything in VS Code if this section makes you hesitate.** It keeps the files and both terminals in one window, and 
gives you Linux commands such as `ls` and `grep`. It also works without, see the second option in steps 4 and 5.

**1. Install the tools, once.** In PowerShell. Leave out the last line if you do not want VS Code:
```powershell
winget install Espressif.EIM
winget install MSYS2.MSYS2
winget install Microsoft.VisualStudioCode
```
Open **ESP-IDF Installation Manager** from the Start menu and install version **v6.1** for **esp32c6** (*Custom Installation*). It also offers to install Git. Then open **MSYS2 UCRT64** from the Start menu and install the compiler:
```sh
pacman -S mingw-w64-ucrt-x86_64-gcc
```

**2. Download the project.** In a new PowerShell window:
```powershell
mkdir C:\esp
cd C:\esp
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
```

**3. Set up VS Code, once.** Skip this step if you do not use it.
1. *File* > *Open Folder*, choose `C:\esp\esp32-multiband-sdr`, and trust the folder.
2. Press `Ctrl+Shift+X`, search for **ESP-IDF** and install the extension by Espressif Systems.
3. Press `F1` (or `Ctrl+Shift+P`), run **Preferences: Open Workspace Settings (JSON)**, paste this and save:
   ```json
   {
       "idf.extensionActivationMode": "always",
       "terminal.integrated.profiles.windows": {
           "MSYS2 UCRT64": {
               "path": "cmd.exe",
               "args": [
                   "/c",
                   "C:\\msys64\\msys2_shell.cmd -defterm -here -no-start -ucrt64"
               ]
           }
       }
   }
   ```
   The first setting is needed because the firmware is in a subfolder, where the extension does not look. The second adds the terminal with Linux commands.
4. Press `F1`, run **Developer: Reload Window**, then **ESP-IDF: Select Current ESP-IDF Version** and choose v6.1.

**4. Flash the firmware.** Look up the number of the UART port in the **Device Manager** under *Ports (COM & LPT)*. It is the entry that is *not* called `USB Serial Device`. Open a terminal with ESP-IDF:
- **VS Code:** press `F1` and run **ESP-IDF: Open ESP-IDF Terminal**.
- **Without:** in the installation manager, choose *Open Dashboard* > *Open IDF Terminal*.

In it, with your number in place of `COM5`:
```powershell
cd C:\esp\esp32-multiband-sdr
scripts\flash.bat COM5
```
Use this script, not the build and flash buttons of the extension: they expect the firmware in the main folder.

**5. Run.**
- **VS Code:** open the menu next to the **+** of the terminal panel, choose **MSYS2 UCRT64**, and type `src/run web`.
- **Without:** double-click `start.bat` in the folder `scripts`, or run `scripts\start.bat` in any terminal.

### macOS
**1. Install the tools, once.** With [Homebrew](https://brew.sh/):
```sh
xcode-select --install
brew install cmake ninja dfu-util ccache python3
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1 --single-branch --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32c6
```

**2. Flash the firmware.** The script finds the UART port, or asks if there are several:
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr
scripts/flash.sh
```

**3. Run.** In the same folder:
```sh
scripts/start.sh
```

### Linux
**1. Install the tools, once.** On Debian, Ubuntu and relatives:
```sh
sudo apt install git wget flex bison gperf python3 python3-pip python3-venv cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0 build-essential alsa-utils
sudo usermod -aG dialout "$USER"
```
**Log out and in again,** so that you may use the ports. Then:
```sh
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1 --single-branch --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32c6
```

**2. Flash the firmware.** The script finds the UART port, or asks if there are several:
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr
scripts/flash.sh
```

**3. Run.** In the same folder:
```sh
scripts/start.sh
```

### Check that it works
Flashing worked if the last line was `Done`. The first start compiles the program. If the page does not open by itself, go to <http://localhost:8073>.

On the page, press the preset **Xtal 2240**. You should see a steady line and, with sound, hear a constant tone. It comes from the crystal on the board, so it needs no antenna. Then try a frequency near you.

- **Next time,** only step 3 is needed. Flash again only if the program says `The firmware is older than this program`.
- **Something is wrong?** See [If something goes wrong](docs/firmware-install.md#if-something-goes-wrong).
- **No board yet?** `src/run --test` checks the program without one, and a [simulated board](docs/test-coverage.md#running-the-tests) lets you try the page.

## How it works

The chip's radio is built for 2.4 GHz Wi-Fi and Bluetooth. The firmware tunes it beyond that range and reads the raw samples through an
undocumented debug facility. It sends them over USB to a program on your computer, which does the decoding and serves the web page.
[Oscillator theory](docs/oscillator-theory.md) explains how a 2.4 GHz chip hears 433 MHz.

| Range, MHz | Reception of external signals |
|---|---|
| 363-492 | verified at 433 and 446 MHz |
| 713-972, 1071-1461 | unverified |
| 1800-2934 | verified |
| 2934-4879 | unverified |
| 4879-5367 | verified at 5190 and 5210 MHz, transmitter close to the board |
| 5367-7321 | unverified |

<img src="media/original/sweep3d.png" width="100%" alt="3D plot of 363 to 7321 MHz over 5 minutes, with signals from a handheld transceiver, cellular base stations, Wi-Fi and Bluetooth">

<sub>Measured by the original project. Orange and blue: reception verified. Gray: unverified.</sub>

## About this fork

Forked on 31 December 2026 from [kbeckmann/esp32-multiband-sdr](https://github.com/kbeckmann/esp32-multiband-sdr) by Konrad Beckmann, who
does not maintain the original. **All credit for the radio work is his.** This fork makes it easier to install and builds on it.

| | Original | This fork |
|---|---|---|
| Frequency ranges, modes, decoders | | the same |
| Windows | no | yes, without WSL |
| macOS | yes | yes, changes not tested yet |
| Linux | in the code, untested | yes |
| Sound on Linux | through a pipe | direct |
| Flash and start | scripts for macOS and Linux | one command on all three, finds the port and opens the page |
| Firmware too old or too new | not noticed | reported in the terminal and on the page |
| APRS on the map | positions | also objects, items and approximate positions |
| Tests without a board | self-tests | also a simulated board |
| Instructions | for users of ESP-IDF | step by step for each system |
| **Used with a real board** | **yes** | **not yet** |

It also fixes more than 20 bugs, see the [changelog](CHANGELOG.md).

## Documentation

- [Installing the firmware](docs/firmware-install.md)
- [Architecture](docs/architecture.md): block diagrams of the original and of this fork, and where the code came from
- [Oscillator theory](docs/oscillator-theory.md): how a 2.4 GHz chip receives 433 MHz
- [Decoders and their sources](docs/decoders.md)
- [Test coverage](docs/test-coverage.md)
- [Software reference](src/README.md): options, user interface, USB protocol
- [The original project](docs/original-project.md) and its [technical report](https://kbeckmann.github.io/esp32-multiband-sdr/docs/findings.html)

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Reports from other boards are especially useful.

## License

[GPL-3.0](LICENSE), like the original. Third-party material and acknowledgments are listed in
[the original README](docs/original-project.md#license); contributors in [CONTRIBUTORS.md](CONTRIBUTORS.md). Regulations on radio reception
differ between countries. Users are responsible for compliance.