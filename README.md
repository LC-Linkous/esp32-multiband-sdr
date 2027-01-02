# esp32-multiband-sdr

[![Tests](https://github.com/LC-Linkous/esp32-multiband-sdr/actions/workflows/tests.yml/badge.svg)](https://github.com/LC-Linkous/esp32-multiband-sdr/actions/workflows/tests.yml)
[![Status: experimental](https://img.shields.io/badge/status-experimental-orange)](#about-this-fork)
[![Board reports: welcome](https://img.shields.io/badge/board%20reports-welcome-brightgreen)](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new?template=hardware_report.yml)
[![License: GPL-3.0](https://img.shields.io/badge/license-GPL--3.0-blue)](LICENSE)
[![Board: XIAO ESP32-C6](https://img.shields.io/badge/board-XIAO%20ESP32--C6-00979d)](#boards)
[![Firmware: ESP-IDF 6.1](https://img.shields.io/badge/ESP--IDF-6.1-e7352c)](docs/firmware-install.md#build-it-yourself)
[![Windows, macOS, Linux](https://img.shields.io/badge/runs%20on-Windows%20%7C%20macOS%20%7C%20Linux-555)](#2-start-the-program)
[![Receive only](https://img.shields.io/badge/radio-receive%20only-2e7d32)](#what-you-can-receive)
[![Based on yet-another-esp32-sdr](https://img.shields.io/badge/based%20on-yet--another--esp32--sdr-6f42c1)](https://github.com/LC-Linkous/yet-another-esp32-sdr)

**Listen to the radio signals around you with a tiny ESP32-C6 board.** Flash it once, plug it in, and tune, scan and decode on a web page.
No soldering, no extra parts. It covers 363 to 7321 MHz, with [gaps](#frequencies-it-can-tune-to), and **only receives.**

<p align="center">
<img src="media/page.png" width="90%" alt="The web page: connection to the board at the top, receiver controls on the left, and a strong signal at 446 MHz in spectrum and waterfall"><br>
<sub>A handheld radio at 446 MHz, received with a XIAO ESP32-C6 and its onboard antenna.</sub>
</p>

**[What you can receive](#what-you-can-receive)** · **[What you need](#what-you-need)** · **[Quick start](#quick-start)** · **[How it works](#how-it-works)** · **[About this fork](#about-this-fork)** · **[Documentation](#documentation)**

> **The firmware is based on [yet-another-esp32-sdr](https://github.com/LC-Linkous/yet-another-esp32-sdr)** since January 2027: its start, its USB
> connection and its report of the board's health. The radio part is that of Konrad Beckmann. See [Architecture](docs/architecture.md#code-added-by-this-fork).

> **Status:** experimental. On 1 January 2027, a XIAO ESP32-C6 received its first signals on Windows and Linux: Wi-Fi and Bluetooth at 2.4 GHz, phone
> towers near 2 GHz, and the voice of a handheld radio at 446 MHz. Most decoders have only been tested with a simulated board so far, see
> [Tested](docs/firmware-install.md#tested). Reports are welcome.

## What you can receive

| | Where | Tried with |
|---|---|---|
| Voice and tones: AM, FM, NFM, SSB, CW | any range [below](#frequencies-it-can-tune-to) | real signals (NFM) |
| DMR calls and text messages | 70 cm band | real signals |
| Wi-Fi networks and frames | 2.4 and 5 GHz | real signals |
| Bluetooth LE devices | 2.4 GHz | real signals |
| APRS, POCSAG pagers, unknown FSK signals | 363-492 MHz | generated signals only |
| Aircraft (ADS-B) | 1090 MHz | generated signals only |
| Drones (Remote ID) | 2.4 GHz | generated signals only |

You can also sweep whole bands, record and replay, and use the board with gqrx or SDR++ through `rtl_tcp`.

**What to expect:** you hear 100 kHz at a time, so no broadcast FM or video. The antenna on the board is made for 2.4 GHz. On other bands, expect strong
or nearby signals only.

## What you need

| Qty | Part | Notes |
|---:|---|---|
| 1 | ESP32-C6 board | see [Boards](#boards) |
| 1 or 2 | USB cable, USB-C on the board's side | must carry data, some cables only charge. The XIAO needs one. Boards with two USB ports need two, or one that you move to the other port after flashing |
| 0 or 1 | antenna for 2.4 GHz, or for the band you want to hear | **some boards need one,** see below |
| 1 | computer with Windows, macOS or Linux | and a web browser |

No soldering and no other parts.

> **Does your board need an external antenna?** Look at the silver module or the edge of the board:
>
> - **It has its own antenna,** such as a zigzag line on the circuit board or a small ceramic block: you can start without another one.
> - **It only has a small round connector,** usually U.FL: **connect an antenna,** or you receive next to nothing. Modules with a `U` at the end of
>   the name, such as ESP32-C6-WROOM-1**U**, are of this kind.
> - **It has both,** like the XIAO: start with its own antenna. Connect another one for other bands, and [select it on the page](#antenna-of-the-xiao).
>
> Antennas on the board are made for 2.4 GHz. For other bands, such as 433 MHz, an external antenna for that band helps a lot. Check that its plug
> fits, and press it on straight and gently: these connectors wear out quickly.

### Boards

A board fits if it has an **ESP32-C6**, a USB port that leads to the chip itself, and at least **4 MB of flash**. Other ESP32 chips do not
work: the firmware uses undocumented registers of the C6.

| Board | USB ports | Flash | Antenna | Status |
|---|---:|---:|---|---|
| **[Seeed XIAO ESP32-C6](https://wiki.seeedstudio.com/xiao_esp32c6_getting_started/)** | 1 | 4 MB | on the board, and a U.FL connector for your own. [Selected on the page](#antenna-of-the-xiao) | **main board of this fork.** Receives at 2.4 GHz and at 445 to 449 MHz, other bands not confirmed yet |
| [ESP32-C6-DevKitC-1](https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32c6/esp32-c6-devkitc-1/user_guide.html) | 2 | 8 MB | on the board. The version with the module WROOM-1U has a connector instead | should work, not tested yet |
| [ESP32-C6-DevKitM-1](https://documentation.espressif.com/esp-dev-kits/en/latest/esp32c6/esp32-c6-devkitm-1/index.html) | 2 | 4 MB | on the board | should work, not tested yet |

The same firmware file is for all of them.

The original project used one board with two USB ports and chip revision v0.2, but does not name the model. Does yours work?
[Tell us](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new/choose), and we add it here.

### Antenna of the XIAO

The XIAO has a switch between its antenna and the connector. On the page, choose under *Receiver* > *Antenna*:

| Setting | Use |
|---|---|
| **Onboard** | the antenna on the board, made for 2.4 GHz. Selected at the start |
| **U.FL** | your own antenna on the small round connector, for example one for 433 MHz. Without an antenna there, you receive very little |
| **Off** | no antenna, as a check: signals from the air get weaker. A line that stays as strong probably comes from the board itself |

The firmware recognizes the XIAO by itself. On other boards, the setting is hidden.

## Quick start

Two steps: put the firmware on the board, once, then start the program on your computer. You do not need ESP-IDF or other ESP32 tools.

### 1. Flash the board
Only needed once, and again for a new version. Flashing replaces what was on the board.

**Connect the board.** The XIAO has one USB port. On boards with two, use the one marked **USB**. No other tools are needed. Close the receiver program, then choose one way:

> **Other versions?** All are under [Releases](https://github.com/LC-Linkous/esp32-multiband-sdr/releases). The last three firmware files are also in [`src/firmware/bin`](src/firmware/bin), with their checksums.

**Windows, in an IDE or a terminal** (suggested)

For example in the terminal of VS Code. You only need [Git](https://git-scm.com/download/win):
```powershell
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr
windows\flash-board.bat
```
It finds the board by itself. It worked if you see `Verified`, then `Done`. Everything for Windows is [in the repository](windows/local/README.md): the program and the firmware.

To choose where the files come from, run `setup.bat` first:

| Command | Takes the files from |
|---|---|
| `windows\setup.bat` | the release on GitHub. If there is none, or no connection, from the repository |
| `windows\setup.bat --local` | the repository, without a download |
| `windows\setup.bat FILE.zip` | a zip file of a release |
| `windows\setup.bat FILE.bin` | the repository, but with this firmware |

It shows the full path of everything it uses.

**Windows, without Git or a terminal**
1. Download `esp32-multiband-sdr-windows-….zip` from the [latest release](https://github.com/LC-Linkous/esp32-multiband-sdr/releases/latest).
2. Right-click it and choose *Extract All*.
3. Double-click **`flash-board.bat`**. It finds the board by itself.

**macOS and Linux, in the terminal**

On Linux, first do the part about `dialout` [below](#linux). On macOS, install the [compiler](#macos) first. Then:
```sh
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr
src/run flash
```
It compiles the program, finds the board, and writes the newest firmware of [`src/firmware/bin`](src/firmware/bin). It worked if you see `Verified`, then `Done`. For another file, write its name at the end: `src/run flash FILE.bin`.

<details>
<summary><b>Any system, in the browser</b> (Chrome or Edge)</summary>

1. Download the `.bin` file from the [latest release](https://github.com/LC-Linkous/esp32-multiband-sdr/releases/latest).
2. Open <https://espressif.github.io/esptool-js/>, press **Connect** and choose the board. The XIAO is called `USB JTAG/serial debug unit`, the UART port of other boards usually `CP210x` or `CH343`.
3. **Change *Flash Address* from `0x1000` to `0x0`.** Set *Flash Size* to `keep` if the page offers it.
4. Choose the file and press **Program**. When it is done, press **Disconnect**.

</details>

**It does not connect?** Hold BOOT, press RESET, release BOOT, then try again. On the XIAO, these are the tiny buttons **B** and **R**. This is only needed if the board does not react, or if it still has the version v0.2.0. You can also [build the firmware yourself](docs/firmware-install.md#build-it-yourself).

### 2. Start the program
**Boards with two USB ports:** use the one marked **USB**. If the program does not find the board, unplug it and plug it in again.

Go to your system: **[Windows](#windows)** · **[macOS](#macos)** · **[Linux](#linux)**

#### Windows
Windows 10 or 11, 64 bit. No WSL needed.

- **In an IDE or a terminal:** `windows\run-sdr.bat`, in the folder `esp32-multiband-sdr`.
- **With a zip file:** double-click **`run-sdr.bat`** in the folder you extracted.

This may take a moment, then a window opens in your default browser.

> **Note: this is a ready-made program.** It is the source in `src`, compiled for you, so that you do not need a compiler. It is not signed, so Windows may warn about an unknown publisher: choose *More info* > *Run anyway*. The folder also contains `esptool.exe` by Espressif, which writes the firmware. Some antivirus programs report it by mistake. To check the download, compare it with `SHA256SUMS.txt` of the release. You can also [compile the program yourself](docs/firmware-install.md#compile-the-program-on-windows), for example to change it: `run-sdr.bat` does not use your changes in `src`, `scripts\start.bat` does.

#### macOS
```sh
xcode-select --install
```
When that is installed:
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr
scripts/start.sh
```

#### Linux
On Debian, Ubuntu and relatives, once:
```sh
sudo apt install git build-essential alsa-utils
sudo usermod -aG dialout "$USER"
```
**Log out and in again,** so that you may use the ports. Then:
```sh
cd ~
git clone https://github.com/LC-Linkous/esp32-multiband-sdr
cd esp32-multiband-sdr
scripts/start.sh
```

### 3. Check that it works
On macOS and Linux, the first start compiles the program, which takes a moment. The terminal then shows `board on` and the name of the port. If the page does not open by itself, go to <http://localhost:8073>.

On the page, press the preset **Xtal 2240**. You should see a steady line and, with sound, hear a constant tone. It comes from the crystal on the board, so it needs no antenna. Then try a frequency near you.

- **Next time,** only start the program again: `run-sdr.bat` on Windows, `scripts/start.sh` on macOS and Linux. `Ctrl+C` in the terminal stops the program. Flash again only if the program says `The firmware is older than this program`.
- **Something is wrong?** See [If something goes wrong](docs/firmware-install.md#if-something-goes-wrong), and the [known issues](#known-issues).
- **No board yet?** `src/run --test` checks the program without one, and a [simulated board](docs/test-coverage.md#running-the-tests) lets you try the page.

### The page in brief

| Part of the page | What it does |
|---|---|
| **Connect board** / **Disconnect** | The program connects by itself. Disconnect to flash the board, or to use the port for something else |
| **Name of the board** | Click it to change to another board at this computer |
| **ID** | The end of the serial number, to tell two boards apart. Not on macOS |
| **Back** | The previous frequency. Key `B` |
| **Lock** | The mouse does not change the frequency. Presets, channels and typing still do. Key `K` |
| **Save** | Your own presets, with a name. They appear under *Tuning* and stay in this browser |
| **Hide controls** | More room for the spectrum. The same button brings them back. Key `T` |
| **Light theme** | Light colors. The waterfall stays dark |
| **Bands at the bottom** | Point at a band to see its name, click to tune. Drag to open that part in the wide view |
| **Record**, at the left | see below |

**To swap boards,** unplug one and plug in the other. The program finds it and goes on at the same frequency. With several boards connected, click
the name of the board and choose.

### Record and save

Open the section **Record** at the left:

| Button | File | Size |
|---|---|---:|
| **Record sound** | what you hear, as WAV | 6 MB per minute |
| **Record raw signal** | everything in the received 100 kHz, as [SigMF](https://sigmf.org) archive. For decoding again, or for other SDR programs | 24 MB per minute |
| **Picture**, **Spectrum**, **Packets** | what is shown now, as PNG or CSV. Your browser saves these | small |

Recordings are in the folder `recordings`, next to the program: `windows\recordings` or `src/recordings`. To use another folder, enter its full path
under **Folder** and press **Use**. In the Windows Explorer, a right click on the folder and *Copy as path* gives you the path. The choice is kept,
and **Default** undoes it. The page lists the recordings for download. A red
mark at the top shows that a recording is running, also if you close the page. In the wide view and during scans, it pauses. To decode a raw
recording again: `windows\sdr.exe -R FILE`, or `src/run -R FILE`.

Recordings can contain conversations of other people. In many countries, you must not publish them.

### Check the board, and send a report

```powershell
windows\diagnose.bat        # Windows
```
```sh
scripts/diagnose.sh         # macOS and Linux
```
Close the program first, or press **Disconnect** on its page. In 2 to 4 minutes, it checks the connection, the receiver, all ranges and the
antennas, and writes a file `esp32-diagnostics-….txt`. **Please send it** with the
[form for board reports](https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new?template=hardware_report.yml), also if everything works: there
are few results from real boards so far. It has levels and counts only, no names, no addresses, and nothing that was received.
[What is checked](docs/test-coverage.md#checks-of-a-real-board)

### Known issues

- **Loud static while nobody transmits.** This is normal for FM. Press **Auto squelch** in the section *Receiver*: the sound, also in recordings, is then
  silent until there is a signal.
- **I hear nothing.** Click the line next to **Mute**, which says *Now listening* or why there is no sound, and choose *in this browser*. The browser
  then plays it, like any other page. Otherwise the program plays it, through the default output of the computer. On Linux, it needs `pulseaudio-utils`
  or `alsa-utils` for this. If it still cannot be heard, it goes to an [output without a loudspeaker](docs/firmware-install.md#if-something-goes-wrong).
- **The sound goes on after I close the page.** The program plays it, so that you can listen without the page. Press **Mute**, close the program, or
  choose *in this browser*.
- **The frequency changes when I drag something.** Clicking or dragging in the spectrum or the waterfall tunes the receiver. The sections on
  the left open and close, but cannot be moved. Press **Back** to return to the previous frequency, and **Lock** to keep it.
- **Firmware v0.2.0 did not connect to the XIAO.** Use v0.3.0 or later. To replace v0.2.0, hold **B**, press **R**, release **B**, then flash.

## How it works

The chip's radio is built for 2.4 GHz Wi-Fi and Bluetooth. The firmware tunes it beyond that range and reads the raw samples through an
undocumented debug facility. It sends them over USB to a program on your computer, which does the decoding and serves the web page.
[Oscillator theory](docs/oscillator-theory.md) explains how a 2.4 GHz chip hears 433 MHz.

### Frequencies it can tune to

The oscillator of the chip runs from 2150 to 2930 MHz. The receiver gets a multiple of 1/6 of it, and the firmware uses more of these multiples than
Wi-Fi does:

> **Frequency = oscillator × ratio**, plus or minus 4 MHz. Example: 2652 MHz × 1/6 = 442 MHz, which receives 446 MHz.

| Ratio | Tunes to, MHz | What is there, depending on the country | Signals received? |
|:---:|---|---|---|
| | *below 363* | *FM radio, air traffic, 2 m band* | ***cannot tune*** |
| 1/6 | **363-492** | military aircraft, 70 cm band, 433 MHz sensors, PMR446, FRS/GMRS | yes, at 433 and 446 MHz. With this fork at 445, 446 and 449 MHz |
| | *492-713* | *television* | ***cannot tune*** |
| 2/6 | **713-972** | phone towers, 868 and 915 MHz sensors, LoRa | not yet, only the crystal of the board |
| | *972-1071* | *distance measuring of aircraft* | ***cannot tune*** |
| 3/6 | **1071-1461** | aircraft (ADS-B), 23 cm band, radar, satellite navigation | not yet, only the crystal of the board |
| | *1461-1800* | *GPS at 1575 MHz, Inmarsat, Iridium, weather satellites* | ***cannot tune*** |
| 5/6 | **1800-2206** | phone towers, DECT | yes, phone towers near 1950 and 2140 MHz |
| 6/6 | **2206-2934** | Wi-Fi, Bluetooth, Zigbee, 13 cm band. **The chip is made for this** | yes |
| 7/6 | **2934-3414** | radar | not yet |
| 9/6 | **3414-4399** | 5G, aircraft altimeters | not yet |
| 10/6 | **4399-4879** | 5G in some countries | not yet |
| 11/6 | **4879-5367** | Wi-Fi at 5 GHz, lower channels | yes, transmitter close to the board |
| 13/6 | **5367-6347** | Wi-Fi at 5 and 6 GHz, FPV video | not yet |
| 14/6 | **6347-6832** | Wi-Fi at 6 GHz | not yet |
| 15/6 | **6832-7321** | Wi-Fi at 6 GHz | not yet |

**This table is calculated.** *Not yet* means that the receiver can be set to these frequencies, but that nobody has confirmed a signal from outside
there. Only 5/6 and 6/6 are strong, all others are less sensitive. A ratio of 4/6 would close the gap with GPS, but this chip does not produce it. Further
ratios exist above 7321 MHz, but are not used. A [search for lower ones](docs/register-search.md) found none.

**The gaps are not a fault.** No ratio leads there, so that another antenna or other settings do not help. The page shows them in the wide view:

<img src="media/tuning-gap.png" width="100%" alt="Wide view from 1225 to 2100 MHz. Between 1461 and 1800 MHz, the spectrum is shaded and says: The chip cannot tune here. To the right are narrow lines and a group of changing signals from 1930 to 1990 MHz">

<sub>Measured with a XIAO ESP32-C6 and its onboard antenna, 1 January 2027, 1225 to 2100 MHz. The signals from 1930 to 1990 MHz are probably phone towers. The
narrow lines every 40 MHz come from the crystal on the board.</sub>

**A handheld radio at 446 MHz,** received with the ratio 1/6. The voice could be understood in the recording:

<img src="media/handheld-446.png" width="100%" alt="Spectrum and waterfall around 446 MHz with one strong signal, which is switched on and off">

<sub>Measured with a XIAO ESP32-C6 and its onboard antenna, 1 January 2027. The radio was a short distance away. It was set to 446.000 MHz and appears at 446.003 MHz.
At 445 and 449 MHz, the difference was similar, 2.0 to 2.5 kHz. This is the error of both crystals together, approx. 5 ppm, see
[Crystal error](docs/oscillator-theory.md#7-crystal-error).</sub>

**Is it a signal, or the board?** A thin, steady line at a multiple of 40 MHz, such as 800, 960, 1200 or 1880 MHz, is the crystal of the board. Press
**Antenna on** at the top, or the key X, to switch the antenna off: signals from outside get weaker. Strong ones do not disappear, as the board itself picks up a little. Signals from outside usually change over time. Phone towers are wide blocks with sharp edges, Wi-Fi is
short stripes approx. 20 MHz wide, and Bluetooth LE small dots at 2402, 2426 and 2480 MHz.

**Phone towers from 2110 to 2180 MHz,** with the antenna on and off:

<img src="media/phone-towers.png" width="100%" alt="Two waterfalls from 2060 to 2260 MHz. With the antenna on, there are bright flickering blocks from 2110 to 2180 MHz. With the antenna off, they are weaker. The thin lines of the crystal stay">

<sub>Measured with a XIAO ESP32-C6 and its onboard antenna, 1 January 2027. Without the antenna, the blocks are 2 to 4 dB weaker on
average, estimated from the colors. The thin lines at multiples of 40 MHz, for example 2080 and 2240 MHz, come from the crystal of the board.</sub>

A measurement of all ranges by the original project is in [its description](docs/original-project.md).

## About this fork

Forked on 31 December 2026 from [kbeckmann/esp32-multiband-sdr](https://github.com/kbeckmann/esp32-multiband-sdr) by Konrad Beckmann, who
does not maintain the original. **All credit for the radio work is his.** This fork makes it easier to install and builds on it.

**The base of the firmware comes from <https://github.com/LC-Linkous/yet-another-esp32-sdr>,** by LC Linkous, which works on the XIAO.
That project is in turn based on [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) by ESPARGOS.

| | Original | This fork |
|---|---|---|
| Frequency ranges, modes, decoders | | the same |
| Windows | no | yes, as a ready-made program, without WSL |
| macOS | yes | yes, changes not tested yet |
| Linux | in the code, untested | yes |
| Sound on Linux | through a pipe | direct, through PipeWire, PulseAudio or ALSA |
| Flash | build it with ESP-IDF | ready-made file, in the terminal or the browser. Or build it, also on Windows |
| Start | `./run web` on macOS and Linux | one command, or a double-click on Windows |
| Receiver does not start | the board does not answer | the board connects and says why |
| Change the board | restart the program | while it runs: unplug one and plug in another, or choose from a list |
| Firmware too old or too new | not noticed | reported in the terminal and on the page |
| Seeed XIAO ESP32-C6 | receives very little | supported, with a choice of the antenna |
| APRS on the map | positions | also objects, items and approximate positions |
| Tests without a board | self-tests | also a simulated board |
| Instructions | for users of ESP-IDF | step by step for each system |
| **Used with a real board** | **yes** | **started:** the XIAO receives at 2.4 GHz and at 445 to 449 MHz |

**The page, and what you can do with it:**

| | Original | This fork |
|---|---|---|
| Connection | found at the start, no control | bar at the top: connect, disconnect, state, name, ID, port and firmware of the board |
| Several boards | the first one found | choose from a list, or swap them while the program runs |
| Without a board | empty spectrum | the page says what is wrong and what to do |
| Antenna of the XIAO | none | onboard, U.FL or off |
| Colors | dark | dark or light |
| Controls at the left | button *Tuner* | *Hide controls* and *Show controls*. Only two sections are open at the start |
| Type a frequency | in MHz | with or without a unit: `446.00625`, `1.09 GHz`, `433920 kHz` |
| Accidental tuning | | *Lock* against it, *Back* to the previous frequency |
| Squelch | fixed threshold | also *Auto squelch*, which follows the noise |
| Error of the crystal | option `-p` | also *Calibrate*: measures it with a known transmitter, and keeps it for each board |
| Presets | built in | also your own, with names, in a separate group |
| Sound | volume and mute | grouped, with the line *Now listening to*, or the reason why there is no sound |
| Where the sound is played | by the program | by the program or in the browser |
| Frequencies that the chip cannot tune to | empty in the wide view | shaded and labeled |
| Overview of all bands at the bottom | a click opens the band plan | a click tunes to the band, dragging opens a part in the wide view. The bands that can be received have more room |
| Record sound or the raw signal | options of the command line | buttons on the page, with a list of the files, in a folder of your choice |
| Format of raw recordings | its own | also [SigMF](https://sigmf.org), which other programs can read |
| Save a picture, the spectrum or the packets | no | yes, as PNG and CSV |
| Status line | numbers | words, with the numbers in a tooltip |
| Check of the board | no | `diagnose`, writes a [report to send](#check-the-board-and-send-a-report) |

It also fixes more than 20 bugs, see the [changelog](CHANGELOG.md).

## Documentation

- [Installing the firmware](docs/firmware-install.md)
- [Architecture](docs/architecture.md): block diagrams of the original and of this fork, and where the code came from
- [Oscillator theory](docs/oscillator-theory.md): how a 2.4 GHz chip receives 433 MHz
- [Register search](docs/register-search.md): is there a way to 144 MHz? None was found in 10 623 settings
- [Decoders and their sources](docs/decoders.md)
- [Test coverage](docs/test-coverage.md)
- [Software reference](src/README.md): options, user interface, USB protocol
- [The original project](docs/original-project.md) and its [technical report](https://kbeckmann.github.io/esp32-multiband-sdr/docs/findings.html)

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Reports from other boards are especially useful.

## License

[GPL-3.0](LICENSE), like the original. Third-party material and acknowledgments are listed in
[the original README](docs/original-project.md#license) and under [code added by this fork](docs/architecture.md#code-added-by-this-fork); contributors in [CONTRIBUTORS.md](CONTRIBUTORS.md). Regulations on radio reception
differ between countries. Users are responsible for compliance.
