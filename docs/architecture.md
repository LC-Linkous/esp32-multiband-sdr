# Architecture

What runs on the board, what runs on the computer, and where the code came from.

- **[Original architecture](#original-architecture):** the project by Konrad Beckmann, at the point where this fork started.
- **[Current architecture](#current-architecture):** what this fork changed. Everything not mentioned there is as in the original.

In short: **the board tunes, captures and reduces the signal until it fits through USB. The host program does the rest,** except for
Wi-Fi at 2.4 GHz and Bluetooth LE, which the chip decodes itself.

---

## Original architecture

Describes the code of commit `e201b8a`, 29 December 2026. Line counts include comments. This section does not change any more.

### The full system

![Block diagram: ESP32-C6 board, USB, host program, speakers, other radio programs and browser](../media/system-overview.svg)

### The firmware

![Block diagram: five modes of the firmware, from command to USB reply](../media/firmware-modes.svg)

Approx. 2,500 lines of C in `src/firmware/main`:

| File | Lines | Job |
|---|---:|---|
| `main.c` | 1,338 | commands, USB, capture loop, decimation, gain control, sweeps |
| `nets.c`, `nets.h` | 363 | Wi-Fi and Bluetooth LE packets decoded by the chip |
| `radio.c`, `radio.h` | 312 | access to the undocumented hardware: PLL, divider, gain, low-pass, capture unit |
| `pulses.h` | 225 | detection of possible ADS-B messages, shared with the host |
| `zoom.h` | 140 | filter and FFT input for narrow sweeps |
| `tuning.h` | 86 | table of the frequency ranges, shared with the host |

#### Startup

`app_main()` reconnects USB, allocates the buffers and starts the Wi-Fi driver. No network is used: the driver only powers and calibrates
the receiver. Then it waits for commands, one per line. **One command runs at a time,** until any byte arrives from the host.

#### Modes

| Mode | Command | Work on the board | Reply |
|---|---|---|---|
| Listen | `T` | continuous capture at 16 MS/s, reduced to 100 kS/s | `SDR1` |
| Listen, ADS-B | `A` | the same capture, but only sections with a possible preamble are sent | `ADS1` |
| Sweep | `S` | 0.2 ms at 80 MS/s and 8 FFTs per capture, in sections of 20 MHz | `SWP1` |
| Zoom | `Z` | 0.2 ms at 80 MS/s or 1 ms at 16 MS/s, filter and FFT for a narrow span | `ZOM1` |
| Raw | `R80` after `N` | 0.2 ms at 80 MS/s, not processed. Used for 802.11 at 5 GHz | `RAW1` |
| Packets | `W`, `L` | the chip decodes Wi-Fi or Bluetooth LE, `nets.c` forwards the packets | `PKT1` |

`N` and `R80` are listed as commands for experiments, but the host program depends on them.

#### Listen mode

Raw capture at 16 MS/s is 64 MB/s, more than USB can carry. The board reduces it to approx. 0.4 MB/s:

1. The capture unit fills one memory bank while the CPU reads the other. They are swapped about every 0.8 ms, without a gap.
2. The CPU shifts the signal by 4 MHz, filters it and keeps one of 160 samples. The budget is 10 CPU cycles per input sample.
3. Every 120 samples form a frame.

Interrupts are off during this time, so the loop feeds USB itself.

### The host program

Approx. 11,000 lines of C in `src`, plus the web page. `run_radio()` in `sdr.c` repeats:

1. **Apply settings** from the web page and send the commands they require.
2. **Look for the board** once per second, if none is connected (web mode).
3. **Read the keyboard.**
4. **Read a frame** from USB, about 830 per second.
5. **Process it:** spectrum, `rtl_tcp`, decoders, recording, audio.

| Part | Files |
|---|---|
| Main loop, options, keyboard | `sdr.c` |
| USB, tuning, sweeps | `board.c` |
| Demodulation, audio | `demod.c`, `audio.c` |
| Narrowband decoders | `decoders.c`, `channel.c`, `dmr*.c`, `voice.c`, `aprs.c`, `pocsag.c`, `fsk.c` |
| Wi-Fi, Bluetooth LE, Remote ID, ADS-B | `wifi.c`, `netscan.c`, `remote_id.c`, `adsb.c` |
| Packet log, recordings | `packets.c`, `record.c` |
| Servers | `web.c`, `rtl_tcp.c` |
| Web page | `index.html`, `bands.js` |

Details of the decoders: [Decoders and their sources](decoders.md).

#### The web page

- **It is a remote control and a display.** It requests `/state` about 12 times per second and draws the result. Clicks are sent to
  `/set`.
- **Audio does not reach the browser.** It is played by the computer that runs the host program.
- **The servers run in their own threads.** The web server and the main loop share `struct web`, the packet log and the lists of
  networks and aircraft, protected by one lock, `web_lock`.
- **Live decoding depends on web mode.** The main loop calls the narrowband decoders from `feed_page()`, which runs only with
  `./run web`. Replaying a recording with `-R` calls them directly.

#### Operating systems

The host program runs on macOS and Linux. Code specific to them is mostly in five files: `board.c` (serial port), `sdr.c` (keyboard),
`web.c` and `rtl_tcp.c` (sockets), `audio.c` (macOS only). The decoders and the signal processing are mostly plain C, but use complex
numbers and extensions that require GCC or Clang.

### Where the code came from

| Source | What comes from it |
|---|---|
| Konrad Beckmann, [original project](original-project.md) | all code of the original, by his account an independent implementation written with some LLM assistance. His findings: PLL limits, reception at 1/6 and 11/6, harmonic model |
| [esp-sdr](https://github.com/ESPARGOS/esp-sdr), GPL-3.0-or-later | registers of the capture unit, start sequence, most of the PHY library calls |
| [eSpDR](https://github.com/h0m3us3r/eSpDR), 0BSD | the divider bit and the 5/6 ratio. It uses an ESP32-S3 with an FPGA, so only the finding was taken over |
| Espressif, ESP-IDF | build system, FreeRTOS, Wi-Fi and Bluetooth drivers |
| Espressif, closed PHY library and chip ROM | nine internal functions for calibration, PLL and registers, declared in `radio.h`. Not documented, which ties the firmware to ESP-IDF 6.1 |

The attributions are those of the original author, in his README, `radio.h` and the technical report. The code has not been compared with
these projects.

### The boundary between board and host

USB is the only connection. The commands and formats are listed in the [software reference](../src/README.md#usb-protocol).

| Shared by both sides | How |
|---|---|
| frequency table | same file, `tuning.h` |
| `PKT1`, `ADS1` | same file, `nets.h` and `pulses.h` |
| `SDR1`, `SWP1`, `ZOM1` | **defined twice**, in `main.c` and in `board.c`/`board.h`. They have to be changed together |
| `RAW1` | no structure: 4 characters, then 16,384 samples of 4 bytes |
| version | **none.** The host cannot tell that the firmware is older |

---

## Current architecture

State of this fork on 1 January 2027. The signal path, from the antenna to the decoders, is that of the original. The fork changed what
is around it: the start of the firmware, the connection between board and host, the operating systems, and the handling of errors.

### What changed

| Part | Original | This fork |
|---|---|---|
| USB formats | defined twice, in `main.c` and in `board.c`/`board.h` | defined once, in `protocol.h` |
| Version of the firmware | unknown to the host | reported by the board, checked when it connects |
| End of a stream | the frame in progress is cut off | the board completes it, and the host recognizes cut frames of older firmware |
| Start of the firmware | switches USB off and on, then starts the receiver. An error restarts the board again and again | from yet-another-esp32-sdr: USB stays on. After an error, the board answers and names the step |
| Reset over USB | switched off | possible, so that the board can be flashed without its buttons |
| Capture unit stops | the board hangs until RESET | the board recovers. In web mode, the host connects again |
| Operating systems | macOS, Linux untested | Windows, macOS, Linux, in separate files |
| Sound | macOS, on Linux only through a pipe | all three |
| Web server | one thread per connection, unlimited | up to 32 connections, 5 s per request |
| `rtl_tcp` | a second client waits | a second client is rejected |
| Tests | self-tests in the program | also a simulated board, see [Test coverage](test-coverage.md) |

Most of this has not run on a real board yet, and nothing on macOS, see [Tested](firmware-install.md#tested).

### The full system now

![Block diagram of this fork: as the original, with protocol.h between board and host, serial.c below board.c, and net.c below the servers](../media/system-current.svg)

### The firmware now

The [modes](#modes) and the [listen mode](#listen-mode) are unchanged. New:

- **`protocol.h`** holds the formats of `SDR1`, `SWP1`, `ZOM1` and `VER1`, and the number `PROTOCOL`. Both sides include this file. A wrong
  size stops the build.
- **Start, from [yet-another-esp32-sdr](https://github.com/LC-Linkous/yet-another-esp32-sdr):** `lines.c` configures the USB unit without
  interrupting the connection, and reads the commands. Then the buffers, the antenna and the receiver are started, in this order.
- **`health.c`, also from there,** keeps the current step of the start in memory that survives a restart. If the previous start crashed, or
  took more than 9 s, the board does not try again until it is restarted from outside: by its button, its cable or the host. It answers `V`, `M`, `B` and `XW_HEALTH?` only.
- **Command `XW_HEALTH?`:** the cause of the last restart, temperature, memory, and whether the receiver works, as one line of JSON. The
  format is that of yet-another-esp32-sdr.
- **Command `V`:** the board replies with `VER1`: its `PROTOCOL`, the version of the source, and whether it has an antenna switch.
- **Clean end of a stream:** a command ends listening. The board drops the complete frames that are still queued, but sends the rest of
  the one in progress. The next reply thus starts where the host expects it.
- **`antenna.c`** recognizes the Seeed XIAO ESP32-C6 by two resistors on its pins, and then switches its antenna on before the receiver is
  calibrated. Command `B` selects the antenna. On other boards, these pins are not driven.
- **Recovery:** interrupts are off while listening, and there is no watchdog. If the capture unit has not filled its memory bank after
  10 ms, normally 0.8 ms, the board leaves the mode and accepts commands again.

### The host program now

Two files separate the operating systems from the rest:

| File | Job | Windows | macOS | Linux |
|---|---|---|---|---|
| `keep.c` | recordings started on the page: WAV and SigMF |
| `folder.c` | the folder for them |
| `crystal.c` | the correction of the crystal for each board |
| `flash.c` | writes the firmware to the board, through the bootloader in the ROM |
| `regsearch.c` | [search for further LO ratios](register-search.md) |
| `serial.c` | find, open, read and write the USB port, read the serial number (not on macOS) | by USB ID | tries every `/dev/cu.usbmodem*` | by USB ID |
| `net.c` | sockets | Winsock | BSD sockets | BSD sockets |
| `audio.c` | sound output | waveOut | AudioToolbox | the program `aplay` |
| `sdr.c`, `web.c` | keyboard, opening the browser, location of the page | differs | differs | differs |

The decoders and the signal processing are plain C and the same everywhere. They need GCC or Clang.

**Connecting to a board:**

1. `serial.c` lists the possible ports.
2. `board.c` opens one, sends `V` and waits for the reply, 5 times 0.5 s, because opening the port can restart the board. Firmware from before
   this fork does not answer, which is treated as "older".
3. It sends `XW_HEALTH?`, if the firmware knows it. If the receiver did not start, the terminal and the page show the reason.
4. It tunes and waits up to 2 s for samples. If there are none, the next port is tried.
5. If the versions differ, the terminal and the page say which side to update.

**Sound in the browser:** the main loop copies the sound to a buffer in `web.c`. If the user chooses this, the page gets it from `/sound` in pieces of
0.1 s and plays them one after the other, with 0.25 s in reserve. The program itself is then silent. Volume and mute are applied by the page.

**Recordings:** the page sends `/record`. The main loop writes the files in `keep.c`, in the folder `recordings` next to the program, so that
they continue while the page is closed. Raw samples become a SigMF archive: a tar file with the samples first, then their description with every
change of the frequency. The page gets the list from `/recordings` and the files from `/recording`. Only names that the program itself gives are
accepted. `/folder` sets another folder, see `folder.c`. It is accepted from the same computer only, also with `-A`, and kept in
`recordings-folder.txt` next to the program. `-R` reads both formats, see `record.c`.

**Changing the board:** the page asks for `/boards`, the ports with their serial numbers, and sends `/link` with one of them, or to disconnect.
The main loop then closes the port and searches again. A port that the user has chosen has priority as long as it exists. After *Disconnect*,
there is no search, so that the port is free. The frequency and all settings belong to the program and stay the same.

**Threads:**

| Thread | Number | Job |
|---|---|---|
| main | 1 | USB, signal processing, decoders |
| web server | 1, and 1 per connection, up to 32 | page and JSON |
| `rtl_tcp` | 1, and 1 for the client | raw samples for other programs |
| sound | 1, on Windows and Linux | on macOS, the system calls the program instead |

### The boundary now

| Shared by both sides | How |
|---|---|
| `VER1`, `SDR1`, `SWP1`, `ZOM1` | `protocol.h` |
| `PKT1`, `ADS1` | `nets.h` and `pulses.h` |
| `RAW1` | no structure: 4 characters, then 16,384 samples of 4 bytes |
| frequency table | `tuning.h` |
| version | `PROTOCOL` in `protocol.h`, to be incremented with every change that breaks older versions |

The commands themselves are not shared: the host writes them as text in `board.c`, the firmware parses them in `main.c`.

### Around the program

| Folder | Content |
|---|---|
| `scripts/` | flash and start with one command, `.sh` for macOS and Linux, `.bat` for Windows |
| `tests/` | `test.sh` runs everything, `fake_board.py` simulates a board, `host.py` tests the program with it, `tuning.c` checks the frequency table |

### Code added by this fork

`protocol.h`, `serial.c`, `net.c`, `scripts/` and `tests/` are new files. Parts of the first three are code of the original that moved
there.

**From other projects:**

| Files | Source |
|---|---|
| `health.c`, `health.h` | [yet-another-esp32-sdr](https://github.com/LC-Linkous/yet-another-esp32-sdr), `firmware/sdr-xw/main/common/xw_health.c`, by LC Linkous. GPL-3.0-or-later |
| `src/diagnose.c` | the same, `tools/hw_collect.py` and `web/js/ui/hwcheck.js`, by LC Linkous. Written again in C. GPL-3.0-only |
| `lines.c`, `lines.h`, sequence in `radio_init()` | the same, `common/burst_serial.c` and `families/c5_c6_c61/receiver.c`. These are modified copies of [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) by ESPARGOS, commit `3ab3b65`. GPL-3.0-or-later |

Taken from commit `145fe7c` of yet-another-esp32-sdr and changed for this project. **Not taken over:** its receiver, which on the C6 covers
approx. 1950 to 2850 MHz and sends short captures instead of a continuous stream, and its images that transmit.
