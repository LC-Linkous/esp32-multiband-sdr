# Installing the firmware

From a new board to the first signal, on Windows, macOS or Linux. Pick your system and follow its steps from top to bottom:

**[Windows](#windows)** · **[macOS](#macos)** · **[Linux](#linux)**, then [check that it works](#check-that-it-works).

The first time takes a while, mostly for downloads. After that, a new firmware takes a minute or two.

**You need**
- **an ESP32-C6 board with two USB ports**, such as the ESP32-C6-DevKitC-1, with at least 4 MB of flash. Other ESP32 chips do not work: the firmware uses undocumented registers of the C6
- **two USB cables that carry data** (some cables only charge)
- several GB of free disk space for ESP-IDF, Espressif's toolkit for building ESP32 firmware
- **ESP-IDF 6.1.** The version matters: the firmware calls functions inside Espressif's radio library that differ between versions

**Two programs, two USB ports.** You flash the *firmware* once, through the port marked **UART**. Then you start the *host program* on your computer, which talks to the board through the other port, marked **USB**. Connect both.

**Shortcuts.** Once the tools are installed, two scripts do the rest: `scripts/flash.sh` finds the port and flashes, `scripts/start.sh` starts the program and opens the page. On Windows they are `scripts\flash.bat` and `scripts\start.bat`, which also work with a double-click. The steps below show what they do.

**Flashing replaces what was on the board.** The hardware is not modified, and you can flash something else later.

---

## Windows

Windows 10 (1809 or newer) or 11, 64 bit. **No WSL needed.** You use two different terminals: Espressif's for the firmware, MSYS2 for the host program.

### 1. Install ESP-IDF, once
In PowerShell:
```powershell
winget install Espressif.EIM
```
Open **ESP-IDF Installation Manager** (`eim`) from the Start menu. Choose **New Installation**, then **Custom Installation**, select the target **esp32c6** and the version **v6.1**. It offers to install Git and Python if they are missing. Keep the suggested folder, or choose one without spaces.

### 2. Open the ESP-IDF terminal
In the installation manager: **Manage Installations** > **Open Dashboard**, then **Open IDF Terminal** next to v6.1. To check it:
```powershell
idf.py --version
```
```
ESP-IDF v6.1
```
The tools are loaded in this window only. If you close it, open it the same way again.

### 3. Download this project
In the same window. The folder must not contain spaces:
```powershell
mkdir C:\esp
cd C:\esp
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
```

### 4. Find the UART port
Connect both USB cables and open the **Device Manager**, section **Ports (COM & LPT)**. There are two new entries:

| Entry | Port |
|---|---|
| `USB Serial Device (COM...)` | the native **USB** port. The program finds it by itself |
| any other name, such as `CP210x` or `CH343` | the **UART** port. **Note its number** |

If names do not help, unplug one cable and see which entry disappears. An entry with a yellow mark needs a driver, see [below](#if-something-goes-wrong).

### 5. Flash
Still in the ESP-IDF terminal, with your number in place of `COM5`:
```powershell
cd C:\esp\esp32-multiband-sdr\src\firmware
idf.py -p COM5 -b 460800 flash
```
The first build compiles about 900 files. **It worked if the last line is `Done`.**

### 6. Install a compiler for the host program, once
In PowerShell, or with the installer from [msys2.org](https://www.msys2.org/):
```powershell
winget install MSYS2.MSYS2
```
Open **MSYS2 UCRT64** from the Start menu. The name matters, there are several. In it:
```sh
pacman -S mingw-w64-ucrt-x86_64-gcc
```
Press Enter to confirm.

### 7. Start
In the UCRT64 terminal, where `C:\` is written `/c/`:
```sh
cd /c/esp/esp32-multiband-sdr/src
./run web
```
It builds the program the first time, then opens the page in your browser. Go on with [Check that it works](#check-that-it-works).

The result is a normal Windows program, `src\sdr.exe`. You can also start it from PowerShell: `.\sdr.exe web`.

---

## macOS

### 1. Install what ESP-IDF needs, once
With [Homebrew](https://brew.sh/):
```sh
xcode-select --install
brew install cmake ninja dfu-util ccache python3
```

### 2. Install ESP-IDF, once
```sh
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1 --single-branch --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32c6
```
If it is somewhere else on your computer, set `IDF_PATH` to that folder.

### 3. Download this project
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr/src
```

### 4. Find the UART port
Connect both USB cables:
```sh
ls /dev/cu.usbmodem* /dev/cu.usbserial*
```
Unplug the cable of the **UART** port and list again. **The entry that disappears is the one you need.** Plug it back in.

### 5. Flash
With your port in place of the example:
```sh
./flash -p /dev/cu.usbmodem1234
```
It loads ESP-IDF, builds and flashes. **It worked if the last line is `Done`.**

### 6. Start
```sh
./run web
```
It builds the program the first time, then opens the page in your browser. Go on with [Check that it works](#check-that-it-works).

---

## Linux

For Debian, Ubuntu and relatives. On other distributions, only the package names in step 1 differ.

### 1. Install what is needed, once
```sh
sudo apt install git wget flex bison gperf python3 python3-pip python3-venv cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0 build-essential alsa-utils
```
Allow your user to use serial ports, **then log out and in again:**
```sh
sudo usermod -aG dialout "$USER"
```

### 2. Install ESP-IDF, once
```sh
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1 --single-branch --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32c6
```
If it is somewhere else on your computer, set `IDF_PATH` to that folder.

### 3. Download this project
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr/src
```

### 4. Find the UART port
Connect both USB cables:
```sh
ls /dev/ttyACM* /dev/ttyUSB*
```
Unplug the cable of the **UART** port and list again. **The entry that disappears is the one you need.** Plug it back in.

### 5. Flash
With your port in place of the example:
```sh
./flash -p /dev/ttyUSB0
```
It loads ESP-IDF, builds and flashes. **It worked if the last line is `Done`.**

### 6. Start
```sh
./run web
```
It builds the program the first time. Open <http://localhost:8073> in your browser. Go on with [Check that it works](#check-that-it-works).

---

## Check that it works

**1. Does the program find the board?** The terminal should show this, with your port and version:
```
for gqrx: rtl_tcp=127.0.0.1:1234
http://localhost:8073
board on COM6, firmware 30277ae
```

**2. Does it receive?** On the page, press the preset **Xtal 2240**. You should hear a constant tone and see a steady line in the spectrum. It is a harmonic of the crystal on the board, so it needs no antenna and no transmitter.

**3. Does the program itself work?** This needs no board:
```sh
./run --test
```
**The last line must be `all passed`.** It takes about 20 seconds.

**4. Is the frequency right?** Every crystal is a little off. Measure a signal of known frequency and correct with `-p`, see [Oscillator theory](oscillator-theory.md#7-crystal-error).

Then tell us how it went: a [reception report](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new/choose) helps, also if nothing was received.

## Updating

```sh
git pull
```
Start the program again, it rebuilds itself. **Flash again only if it asks for it:** it then says `The firmware is older than this program`.

## If something goes wrong

**Flashing**

| You see | Try |
|---|---|
| `idf.py` is not recognized, or not found | Windows: use the ESP-IDF terminal, [step 2](#2-open-the-esp-idf-terminal), not a normal one |
| `ESP-IDF not found in ...` | ESP-IDF is not installed, or in another folder: set `IDF_PATH` |
| `ESP-IDF Python virtual environment ... not found` | run `./install.sh esp32c6` in the folder of ESP-IDF |
| no port in the list | another USB cable (it must carry data), then another USB socket |
| Windows: a port with a yellow mark | the chip of the UART port has no driver. Its name is printed on the board or in the manual, usually [CP210x](https://www.silabs.com/developers/usb-to-uart-bridge-vcp-drivers) or CH343 |
| the board does not answer | hold BOOT, press RESET, release BOOT, then flash again. Check that it is the UART port |
| the port is busy | something else uses it: a serial monitor, an IDE, or this program |

**Starting**

| You see | Try |
|---|---|
| `no board found`, or the page says `No receiver` | connect the native **USB** port as well. On Linux: did you log out after `usermod`? Otherwise name the port: `./run -d COM6 web` |
| `The firmware is older than this program` | flash again. The program continues, but may not work correctly |
| `The firmware is newer than this program` | `git pull`, then start again |
| `cannot open the port: ... in use` | the program is already running, or another one uses 8073. Choose another: `./run -P 8080 web` |
| `gcc: command not found`, on Windows | wrong terminal: open **MSYS2 UCRT64** |
| `audio output not available` | no sound device is active. On Linux, also check that `alsa-utils` is installed |
| no reaction from the board any more | press RESET. The firmware runs without a watchdog, so it does not recover by itself |
| the page does not open from another computer | on purpose. `-A` allows it, **without a password:** only in a network you trust |

`-r FILE` overwrites an existing recording without asking. Use a new name each time.

On Windows and Linux, the program recognizes the board by its USB ID. On macOS, the search sends a command to every `/dev/cu.usbmodem*` device in turn: with several of them connected, name the port with `-d`.

## Tested

| | Windows | macOS | Linux |
|---|---|---|---|
| Host program builds, self-tests pass | yes, under Wine | by the original project | yes, Ubuntu 24.04 |
| Page, sweep and `rtl_tcp` with a simulated board | yes, under Wine | not yet | yes |
| Sound | yes, under Wine | by the original project | yes, with a virtual sound card |
| Firmware builds | not yet | by the original project | yes, ESP-IDF 6.1 |
| **With a real board** | **not yet** | by the original project | **not yet** |

31 December 2026. The changes of this fork have not run on macOS yet. If you fill a gap, please [tell us](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new/choose).
