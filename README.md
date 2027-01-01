# esp32-multiband-sdr

An unmodified ESP32-C6 board as a software-defined radio, from 363 to 7321 MHz with gaps. **Receive only.**

This is a fork of [kbeckmann/esp32-multiband-sdr](https://github.com/kbeckmann/esp32-multiband-sdr) by Konrad Beckmann, whose original is
not maintained. All credit for the radio work is his. The fork was started on 31 December 2026 to document the project and develop it
further. Changes are listed in the [changelog](CHANGELOG.md).

<img src="media/original/sweep3d.png" width="100%" alt="3D plot of 363 to 7321 MHz over 5 minutes, with signals from a handheld transceiver, cellular base stations, Wi-Fi and Bluetooth">

<sub>Measured by the original project. Orange and blue: reception verified. Gray: unverified.</sub>

## How it works

The firmware tunes the 2.4 GHz receiver of the chip beyond its specified range, captures raw I/Q samples through an undocumented debug
facility, and streams a bandwidth of 100 kHz over USB. A host program demodulates and decodes them and serves the user interface as a web
page.

| Range, MHz | Reception of external signals |
|---|---|
| 363-492 | verified at 433 and 446 MHz |
| 713-972, 1071-1461 | unverified |
| 1800-2934 | verified |
| 2934-4879 | unverified |
| 4879-5367 | verified at 5190 and 5210 MHz, transmitter close to the board |
| 5367-7321 | unverified |

## Quick start

**You need** an ESP32-C6 board with two USB ports, such as the ESP32-C6-DevKitC-1, two USB cables that carry data, and several GB of free disk space.

**Connect both USB ports.** The one marked **UART** is for flashing, the one marked **USB** is for receiving. Flashing replaces what was on the board, and you only do it once.

Go to your system: **[Windows](#windows)** · **[macOS](#macos)** · **[Linux](#linux)**. The [installation guide](docs/firmware-install.md) explains every step in detail.

### Windows
Windows 10 or 11, 64 bit, no WSL needed.

**1. Install the tools, once.** In PowerShell:
```powershell
winget install Espressif.EIM
winget install MSYS2.MSYS2
```
Open **ESP-IDF Installation Manager** from the Start menu and install version **v6.1** for **esp32c6** (*Custom Installation*). Then open **MSYS2 UCRT64** from the Start menu and install the compiler:
```sh
pacman -S mingw-w64-ucrt-x86_64-gcc
```

**2. Flash the firmware.** Look up the number of the UART port in the **Device Manager** under *Ports (COM & LPT)*. It is the entry that is *not* called `USB Serial Device`. In the installation manager, choose *Open Dashboard* > *Open IDF Terminal*, and use your number in place of `COM5`:
```powershell
mkdir C:\esp
cd C:\esp
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr\src\firmware
idf.py -p COM5 -b 460800 flash
```

**3. Run.** In the **MSYS2 UCRT64** terminal:
```sh
cd /c/esp/esp32-multiband-sdr/src
./run web
```

### macOS
**1. Install the tools, once.** With [Homebrew](https://brew.sh/):
```sh
xcode-select --install
brew install cmake ninja dfu-util ccache python3
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1 --single-branch --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32c6
```

**2. Flash the firmware.** List the ports, with and without the UART cable. The entry that disappears is the UART port. Use it in place of the example:
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr/src
ls /dev/cu.usb*
./flash -p /dev/cu.usbmodem1234
```

**3. Run.** In the same folder:
```sh
./run web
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

**2. Flash the firmware.** List the ports, with and without the UART cable. The entry that disappears is the UART port. Use it in place of the example:
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr/src
ls /dev/ttyACM* /dev/ttyUSB*
./flash -p /dev/ttyUSB0
```

**3. Run.** In the same folder:
```sh
./run web
```

### Check that it works
Flashing worked if the last line was `Done`. The first `./run` compiles the program. If the page does not open by itself, go to <http://localhost:8073>.

On the page, press the preset **Xtal 2240**. You should see a steady line and, with sound, hear a constant tone. It comes from the crystal on the board, so it needs no antenna. Then try a frequency near you.

- **Next time,** only step 3 is needed. Flash again only if the program says `The firmware is older than this program`.
- **Something is wrong?** See [If something goes wrong](docs/firmware-install.md#if-something-goes-wrong).
- **No board yet?** `./run --test` checks the program without one, and a [simulated board](docs/test-coverage.md#running-the-tests) lets you try the page.

> **What is tested:** the original was used on macOS with one board. Windows and Linux have only been tested with a simulated board so far, see [Tested](docs/firmware-install.md#tested). Reports are welcome.

## Documentation

- [Installing the firmware](docs/firmware-install.md)
- [Architecture](docs/architecture.md): block diagrams of firmware and host program, and where the code came from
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
