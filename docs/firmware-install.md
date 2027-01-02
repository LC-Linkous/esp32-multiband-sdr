# Installing the firmware

Two ways:

- **[Ready-made file](#ready-made-file):** a few minutes, without ESP-IDF.
- **[Build it yourself](#build-it-yourself):** if you want to change the firmware, or do not want to run a file somebody else built.

**Two programs.** You flash the *firmware* once. Then you start the *host program* on your computer, which talks to the board.

**One or two USB ports.** The **Seeed XIAO ESP32-C6** has one, for both. Boards with two receive through the one marked **USB**, which can also be used for flashing.

**The same firmware is for all boards.** It recognizes the XIAO and switches its antenna on.

**Flashing replaces what was on the board.** The hardware is not modified, and you can flash something else later.

## Ready-made file

For boards with an ESP32-C6 and at least 4 MB of flash. Other ESP32 chips do not work. The files are in the [latest release](https://github.com/LC-Linkous/esp32-multiband-sdr/releases/latest). If there is none, or if it is not recent, take one of the [backups](../src/firmware/bin/README.md).

Follow the [quick start](../README.md#1-flash-the-board): on Windows with `flash-board.bat`, on macOS and Linux with `src/run flash`, or in the browser.

**How it works:** the ESP32-C6 has a bootloader that cannot be overwritten. The program starts it over USB, checks that the chip is an ESP32-C6 and not locked, and that the file is a complete firmware. Then it writes the file, and the chip calculates a checksum of what it has received. If this is interrupted, flash it again. The code is in `src/flash.c`. To choose the port: `src/run -d /dev/ttyACM0 flash`, or `windows\flash-board.bat COM5`.

Tested with a XIAO ESP32-C6 on Debian Linux, on 1 January 2027. On Windows and macOS, not yet with a real board. If it fails, use `esptool` as below, and please [tell us](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new/choose).

**With your own `esptool`,** on any system with [Python](https://www.python.org/) and your port in place of `COM5`, for example `/dev/ttyUSB0`. Run it in the folder with the downloaded file, and put the name of that file at the end:
```sh
python -m pip install esptool
python -m esptool --chip esp32c6 --port COM5 write-flash 0x0 esp32-multiband-sdr-esp32c6-v0.12.0.bin
```
On macOS and Linux, write `python3`. Linux may ask for a virtual environment first. `esptool` 4 and older spell the command `write_flash`.

**It is one file with everything in it, for address `0x0`.** At another address, the board does not start, although the tool reports no error.

**Check the download,** if you like. The result must be the line in `SHA256SUMS.txt` of the release:
```sh
sha256sum esp32-multiband-sdr-esp32c6-v0.12.0.bin      # Linux
shasum -a 256 esp32-multiband-sdr-esp32c6-v0.12.0.bin  # macOS
Get-FileHash esp32-multiband-sdr-esp32c6-v0.12.0.bin   # PowerShell, prints capital letters
```

**Where it comes from:** `scripts/build-firmware.sh v0.12.0`, with ESP-IDF 6.1, from the source at the tag of the release. The same source gives the same file, byte for byte, so that you can check this yourself.

Then [start the program](../README.md#2-start-the-program).

---

## Compile the program on Windows

Only needed if you want to change the host program. Otherwise use the [ready-made one](../README.md#windows). You do not need ESP-IDF for this.

1. Install [Git](https://git-scm.com/download/win), and [MSYS2](https://www.msys2.org/) in the folder `C:\msys64` it suggests.
2. In PowerShell, install the compiler:
   ```powershell
   C:\msys64\usr\bin\bash.exe -lc "pacman -S --noconfirm mingw-w64-ucrt-x86_64-gcc"
   ```
3. Download this project and start it. It compiles the program whenever the source has changed:
   ```powershell
   git clone https://github.com/LC-Linkous/esp32-multiband-sdr
   cd esp32-multiband-sdr
   scripts\start.bat
   ```

The zip file of a release is built by `scripts/build-windows.sh`, on Linux.

---

## Build it yourself

**[Windows](#windows)** · **[macOS](#macos)** · **[Linux](#linux)**, then [check that it works](#check-that-it-works).

The first time takes a while, mostly for downloads. After that, a new firmware takes a minute or two.

**You need**
- **an ESP32-C6 board** with at least 4 MB of flash, see [Boards](../README.md#boards). Other ESP32 chips do not work: the firmware uses undocumented registers of the C6
- **a USB cable that carries data** (some cables only charge). Two for boards with two USB ports
- several GB of free disk space for ESP-IDF, Espressif's toolkit for building ESP32 firmware
- **ESP-IDF 6.1.** The version matters: the firmware calls functions inside Espressif's radio library that differ between versions

**Shortcuts.** Once the tools are installed, two scripts do the rest: `scripts/flash.sh` finds the port and flashes, `scripts/start.sh` starts the program and opens the page. On Windows they are `scripts\flash.bat` and `scripts\start.bat`, which also work with a double-click. The steps below show what they do.

---

## Windows
Windows 10 or 11, 64 bit. No WSL needed. Everything happens in one **PowerShell** window.

> **Suggested: use the terminal in [VS Code](https://code.visualstudio.com/)** (*Terminal* > *New Terminal*). You see the files next to it, and the commands are the same. No extensions needed.

**1. Install the tools, once.**
```powershell
winget install Git.Git
winget install Espressif.EIM-CLI
winget install MSYS2.MSYS2
```
**Close the window and open a new one,** so that it finds them. In VS Code, close and reopen VS Code itself.

**`winget` is not recognized?** Some computers do not have it. Use the normal installers instead: [Git](https://git-scm.com/download/win), [Espressif's installation manager](https://dl.espressif.com/dl/eim/) (the command line version, called CLI) and [MSYS2](https://www.msys2.org/), in the folder `C:\msys64` it suggests.

**2. Install ESP-IDF and the compiler, once.** The first command downloads a lot and takes the longest:
```powershell
eim install -i v6.1 -t esp32c6 -a true
C:\msys64\usr\bin\bash.exe -lc "pacman -S --noconfirm mingw-w64-ucrt-x86_64-gcc"
```
The first one worked if it ends with `Now you can start using IDF tools`. The version matters, other versions of ESP-IDF do not work.

**3. Download this project.** The folder must not contain spaces:
```powershell
mkdir C:\esp
cd C:\esp
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr
```

**4. Flash the board.** Plug in both USB cables, then:
```powershell
scripts\flash.bat
```
It lists the ports and asks for one. XIAO: type the one with the note, here `COM6`. Board with two USB ports: type the other one, here `COM5`:
```
  Silicon Labs CP210x USB to UART Bridge (COM5)
  USB Serial Device (COM6)   built-in USB of the chip
```
The first time takes several minutes. **It worked if you see `Done`.**

**5. Run.**
```powershell
scripts\start.bat
```
The first time, it compiles the program. Then the page opens in your browser, and the terminal shows `board on COM6`. `Ctrl+C` stops it.

Go on with [Check that it works](#check-that-it-works).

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
board on COM6, firmware v0.12.0, antenna: onboard, last restart: usb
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
Start the program again. `scripts/start` rebuilds it, `windows\run-sdr.bat` takes the new files of the repository. **Flash again only if it asks for it:** it then says `The firmware is older than this program`.

## If something goes wrong

For problems with the board, run the [diagnostics](../README.md#check-the-board-and-send-a-report) first. They often show the cause, and the
report helps us to help you.

**Flashing**

| You see | Try |
|---|---|
| `idf.py` is not recognized, or not found | Windows: use the ESP-IDF terminal, or `scripts\flash.bat`, which finds it |
| `ESP-IDF not found in ...` | ESP-IDF is not installed, or in another folder: set `IDF_PATH` |
| `ESP-IDF Python virtual environment ... not found` | run `./install.sh esp32c6` in the folder of ESP-IDF |
| no port in the list | another USB cable (it must carry data), then another USB socket |
| Windows: a port with a yellow mark | the chip of the UART port has no driver. Its name is printed on the board or in the manual, usually [CP210x](https://www.silabs.com/developers/usb-to-uart-bridge-vcp-drivers) or CH343 |
| `eim` or `git` is not recognized, on Windows | close the window and open a new one |
| flashing went well, but the program finds no board | with the ready-made file: was the address `0x0`? Then press RESET |
| the board does not answer | hold BOOT, press RESET, release BOOT, then flash again. Check that it is the UART port. On the XIAO, the buttons are **B** and **R**. Needed if it has the version v0.2.0 |
| the port is busy | something else uses it: a serial monitor, an IDE, or this program. Press *Disconnect* on its page |

**Starting**

| You see | Try |
|---|---|
| XIAO: only very strong signals | the terminal must show `antenna: onboard`, or `U.FL connector` with your own antenna. Otherwise the board was not recognized: start with `-a onboard` or `-a ufl`, and please tell us |
| `... its receiver did not start (...)` | unplug the board and plug it in again. With `brownout`: another cable or USB socket. If it stays, please [tell us](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new/choose) the text in brackets |
| `The board on COM... does not answer` | unplug the board and plug it in again, without holding a button. After flashing, it waits for this. If it stays, flash it again |
| `no board found`, or the page says `No receiver` | connect the native **USB** port as well. On Linux: did you log out after `usermod`? Otherwise name the port: `./run -d COM6 web` |
| `The firmware is older than this program` | flash again. The program continues, but may not work correctly |
| `The firmware is newer than this program` | `git pull`, then start again |
| `cannot open the port: ... in use` | the program is already running, or another one uses 8073. Choose another: `./run -P 8080 web` |
| `gcc: command not found`, on Windows | wrong terminal: open **MSYS2 UCRT64** |
| `cannot open port 8073` | the program is already running. Open <http://localhost:8073>, or end it with Ctrl+C in its terminal. On macOS and Linux, if you cannot find it: `pkill -x sdr` |
| Linux: `sound: through pacat`, but nothing can be heard | the default output is a different one, for example a monitor. `pactl list short sinks` lists them, `pactl set-default-sink NAME` changes it. Or let the browser play the sound: click the line next to **Mute** |
| `no sound: …` | the reason follows. On Linux, install `alsa-utils` or `pulseaudio-utils`. The program then starts the sound by itself |
| no reaction from the board any more | wait a few seconds: the firmware recovers from the one known cause. Otherwise press RESET, as it runs without a watchdog |
| the page does not open from another computer | on purpose. `-A` allows it, **without a password:** only in a network you trust |

`-r FILE` overwrites an existing recording without asking. Use a new name each time.

On Windows and Linux, the program recognizes the board by its USB ID. On macOS, the search sends a command to every `/dev/cu.usbmodem*` device in turn: with several of them connected, name the port with `-d`.

## Tested

| | Windows | macOS | Linux |
|---|---|---|---|
| Host program builds, self-tests pass | yes, under Wine | by the original project | yes, Ubuntu 24.04 |
| Page, sweep and `rtl_tcp` with a simulated board | yes, under Wine | not yet | yes |
| Sound | yes, under Wine | by the original project | yes, with a virtual sound card |
| Ready-made file, flashed on a board | yes, XIAO ESP32-C6, firmware v0.5.0, with `esptool` | **not yet** | yes, XIAO ESP32-C6, firmware v0.9.0, with `src/run flash` |
| Ready-made program | yes, under Wine | none | none |
| Firmware builds | not yet | by the original project | yes, ESP-IDF 6.1 |
| **With a real board** | connects, receives the crystal at 2440 MHz and signals at 2.4 GHz, with sound. Other bands and decoders: **not yet** | by the original project | connects, receives the crystal at 2440 MHz and a handheld radio at 445, 446 and 449 MHz, with its voice. Sound by the program and in the browser. Decoders: **not yet** |

1 January 2027. The changes of this fork have not run on macOS yet. If you fill a gap, please [tell us](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new/choose).
