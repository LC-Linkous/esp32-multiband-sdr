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

## Getting started

**You need** an ESP32-C6 board with two USB ports, such as the ESP32-C6-DevKitC-1, two USB data cables, and a computer with Windows, macOS or Linux.

### 1. Flash the firmware, once
Follow the steps for your system: **[Windows](docs/firmware-install.md#windows)** · **[macOS](docs/firmware-install.md#macos)** · **[Linux](docs/firmware-install.md#linux)**. They install Espressif's tools, download this project and write the firmware to the board.

### 2. Start the program
In the folder `src`, with both USB ports of the board connected:

| | Terminal | Command |
|---|---|---|
| **Windows** | MSYS2 UCRT64 | `./run web` |
| **macOS** | Terminal | `./run web` |
| **Linux** | any | `./run web`, with sound: `./run -w - web \| aplay` |

The first start compiles the program. If the page does not open by itself, go to <http://localhost:8073>.

### 3. Check that it receives
Press the preset **Xtal 2240**. You should hear a constant tone and see a steady line. It comes from the crystal on the board, so it needs no antenna. Then try a frequency near you.

Something is wrong? See [If something goes wrong](docs/firmware-install.md#if-something-goes-wrong). No board yet? `./run --test` checks the program without one.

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
