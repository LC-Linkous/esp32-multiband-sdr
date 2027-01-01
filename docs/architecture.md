# Architecture

What runs on the board, what runs on the computer, and where the code came from. Line counts are those
of the original, commit `e201b8a`, and include comments.

In short: **the board tunes, captures and reduces the signal until it fits through USB. The host program does the rest,** except for
Wi-Fi at 2.4 GHz and Bluetooth LE, which the chip decodes itself.

## 1. The full system

![Block diagram: ESP32-C6 board, USB, host program, speakers, other radio programs and browser](../media/system-overview.svg)

## 2. The firmware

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
| `protocol.h` | new | USB formats and protocol version, shared with the host. Added in this fork |

### Startup

`app_main()` reconnects USB, allocates the buffers and starts the Wi-Fi driver. No network is used: the driver only powers and calibrates
the receiver. Then it waits for commands, one per line. **One command runs at a time,** until any byte arrives from the host.

### Modes

| Mode | Command | Work on the board | Reply |
|---|---|---|---|
| Listen | `T` | continuous capture at 16 MS/s, reduced to 100 kS/s | `SDR1` |
| Listen, ADS-B | `A` | the same capture, but only sections with a possible preamble are sent | `ADS1` |
| Sweep | `S` | 0.2 ms at 80 MS/s and 8 FFTs per capture, in sections of 20 MHz | `SWP1` |
| Zoom | `Z` | 0.2 ms at 80 MS/s or 1 ms at 16 MS/s, filter and FFT for a narrow span | `ZOM1` |
| Raw | `R80` after `N` | 0.2 ms at 80 MS/s, not processed. Used for 802.11 at 5 GHz | `RAW1` |
| Packets | `W`, `L` | the chip decodes Wi-Fi or Bluetooth LE, `nets.c` forwards the packets | `PKT1` |

`N` and `R80` are listed as commands for experiments, but the host program depends on them.

### Listen mode

Raw capture at 16 MS/s is 64 MB/s, more than USB can carry. The board reduces it to approx. 0.4 MB/s:

1. The capture unit fills one memory bank while the CPU reads the other. They are swapped about every 0.8 ms, without a gap.
2. The CPU shifts the signal by 4 MHz, filters it and keeps one of 160 samples. The budget is 10 CPU cycles per input sample.
3. Every 120 samples form a frame.

Interrupts are off during this time, so the loop feeds USB itself.

## 3. The host program

Approx. 11,000 lines of C in `src`, plus the web page. `run_radio()` in `sdr.c` repeats:

1. **Apply settings** from the web page and send the commands they require.
2. **Look for the board** once per second, if none is connected (web mode).
3. **Read the keyboard.**
4. **Read a frame** from USB, about 830 per second.
5. **Process it:** spectrum, `rtl_tcp`, decoders, recording, audio.

| Part | Files |
|---|---|
| Main loop, options, keyboard | `sdr.c` |
| USB, tuning, sweeps | `board.c`, `serial.c` |
| Demodulation, audio | `demod.c`, `audio.c` |
| Narrowband decoders | `decoders.c`, `channel.c`, `dmr*.c`, `voice.c`, `aprs.c`, `pocsag.c`, `fsk.c` |
| Wi-Fi, Bluetooth LE, Remote ID, ADS-B | `wifi.c`, `netscan.c`, `remote_id.c`, `adsb.c` |
| Packet log, recordings | `packets.c`, `record.c` |
| Servers | `web.c`, `rtl_tcp.c`, `net.c` |
| Web page | `index.html`, `bands.js` |

Details of the decoders: [Decoders and their sources](decoders.md).

### The web page

- **It is a remote control and a display.** It requests `/state` about 12 times per second and draws the result. Clicks are sent to
  `/set`.
- **Audio does not reach the browser.** It is played by the computer that runs the host program.
- **The servers run in their own threads.** The web server and the main loop share `struct web`, the packet log and the lists of
  networks and aircraft, protected by one lock, `web_lock`.
- **Live decoding depends on web mode.** The main loop calls the narrowband decoders from `feed_page()`, which runs only with
  `./run web`. Replaying a recording with `-R` calls them directly.

### Operating systems

The host program runs on Windows, macOS and Linux. The differences are in a few places:

| File | Difference |
|---|---|
| `serial.c` | USB port: opening, reading with a timeout, finding the board |
| `net.c` | sockets |
| `audio.c` | sound output: waveOut on Windows, AudioToolbox on macOS, the program `aplay` on Linux |
| `sdr.c`, `web.c` | keyboard, opening the browser, location of the page |

The decoders and the signal processing are plain C, but use complex numbers and extensions that require GCC or Clang.

## 4. Where the code came from

| Source | What comes from it |
|---|---|
| Konrad Beckmann, [original project](original-project.md) | the code this fork started from, by his account an independent implementation written with some LLM assistance. His findings: PLL limits, reception at 1/6 and 11/6, harmonic model |
| [esp-sdr](https://github.com/ESPARGOS/esp-sdr), GPL-3.0-or-later | registers of the capture unit, start sequence, most of the PHY library calls |
| [eSpDR](https://github.com/h0m3us3r/eSpDR), 0BSD | the divider bit and the 5/6 ratio. It uses an ESP32-S3 with an FPGA, so only the finding was taken over |
| Espressif, ESP-IDF | build system, FreeRTOS, Wi-Fi and Bluetooth drivers |
| Espressif, closed PHY library and chip ROM | nine internal functions for calibration, PLL and registers, declared in `radio.h`. Not documented, which ties the firmware to ESP-IDF 6.1 |

The attributions are those of the original author, in his README, `radio.h` and the technical report. The code has not been compared with
these projects.

## 5. The boundary between board and host

USB is the only connection. The commands and formats are listed in the [software reference](../src/README.md#usb-protocol).

| Shared by both sides | How |
|---|---|
| frequency table | same file, `tuning.h` |
| `VER1`, `SDR1`, `SWP1`, `ZOM1` | same file, `protocol.h` |
| `PKT1`, `ADS1` | same files, `nets.h` and `pulses.h` |
| `RAW1` | no structure: 4 characters, then 16,384 samples of 4 bytes |
| version | `PROTOCOL` in `protocol.h`. The host asks for it with `V` when it opens the port and reports a difference |

The commands themselves are not shared: the host writes them as text in `board.c`, the firmware parses them in `main.c`.
