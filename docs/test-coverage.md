# Test coverage

## Running the tests

```sh
tests/test.sh
```

Requires no board and takes approx. two minutes. The last line is `all passed`, and the exit status 0, if there is no error. Tests whose
tools are missing are skipped with a message: `python3` for the simulated board, `curl` and `node` for the web server and the page,
`shellcheck` for the scripts.

| File | Content |
|---|---|
| `tests/test.sh` | builds the program, also with sanitizers, and runs everything below |
| `src/run --test` | the self-tests of the demodulators and decoders, with synthetic signals. Approx. 20 s |
| `tests/tuning.c` | the table in `tuning.h` against the model in [Oscillator theory](oscillator-theory.md) |
| `tests/host.py` | the host program with a simulated board: page, sweep, retuning, channel occupancy, slow connections, `rtl_tcp`, versions, audio, recordings |
| `tests/fake_board.py` | the simulated board. Also useful by itself, to try the page without hardware |

To work without hardware, on macOS or Linux:

```sh
python3 tests/fake_board.py      # prints its port and keeps running
src/run -d PORT web              # in another terminal
```

It sends a constant carrier at 2440 MHz. On Windows, `tests/test.sh` runs in the MSYS2 UCRT64 terminal, without the simulated board.

## On GitHub

Every push to `main` and every pull request runs [these tests](https://github.com/LC-Linkous/esp32-multiband-sdr/actions/workflows/tests.yml) on GitHub's computers, without a board:

| Job | What it does |
|---|---|
| Linux, gcc and clang | `tests/test.sh`, and the links between the documents with `tests/links.py` |
| macOS | `tests/test.sh` |
| Windows, compiled with MSYS2 | `tests/test.sh`, without the simulated board |
| Firmware | builds the ready-made firmware file with ESP-IDF 6.1 |
| Windows package | builds the zip file for Windows |
| Windows, ready-made package | `tests/windows.ps1`, once with the files in the repository and once with this zip file: self-tests, flash tool, list of the ports, page |

**What they cannot tell:** whether the firmware runs on a board, whether anything is received, and whether there is sound.

The firmware and the zip file of each run can be downloaded at the bottom of its page for 14 days.

**Release:** build the files with the three scripts named in `scripts/update-local.sh`, enter the new version where this script tells you, commit, and push a tag with the same name, for example `v0.4.0`. If all jobs pass, the files appear as a *draft* under [Releases](https://github.com/LC-Linkous/esp32-multiband-sdr/releases). Test the firmware on a board, then publish the draft.

## The self-tests

58 checks:

| Area | Checks | Content |
|---|---:|---|
| Demodulator | 12 | tone, level and SNR in AM, FM, NFM, USB, LSB, CW; rejection of the adjacent channel or opposite sideband |
| ADS-B | 5 | noise only, messages at 24, 16 and 13 dB SNR, decoded fields |
| Generic FSK | 5 | four packet formats, false packets in noise |
| POCSAG | 7 | three baud rates with bit errors, numeric and tone-only messages, damaged codeword, noise only |
| DMR | 12 | calls, text, positions, invalid position, messages of a manufacturer, weak signal, repeater, noise only, deinterleaver for voice |
| APRS | 11 | plain, timed, approximate, compressed and Mic-E positions, objects, items, weather data, message, noise only |
| 802.11 | 5 | block ack, VHT header, truncated beacon, frame of the chip, noise only |
| Remote ID | 1 | synthetic packets |

## Line coverage of the self-tests

Measured at the start of this fork, commit `e201b8a`, on 31 December 2026 with gcc 13.3 on Ubuntu 24.04. `tests/host.py` is not included: it
covers a large part of the files at the end of the table.

| File | Lines | Covered |
|---|---:|---:|
| `channel.c` | 26 | 100 % |
| `dmr_fec.c` | 199 | 100 % |
| `firmware/main/pulses.h` | 63 | 100 % |
| `fsk.c` | 408 | 98 % |
| `pocsag.c` | 277 | 97 % |
| `aprs.c` | 237 | 97 % |
| `demod.c` | 160 | 96 % |
| `wifi.c` | 412 | 95 % |
| `voice.c` | 25 | 92 % |
| `dmr.c` | 316 | 90 % |
| `remote_id.c` | 156 | 87 % |
| `adsb.c` | 379 | 75 % |
| `dmr_data.c` | 268 | 68 % |
| `util.c` | 29 | 52 % |
| `packets.c` | 61 | 44 % |
| `util.h` | 23 | 43 % |
| `decoders.c` | 21 | 14 % |
| `sdr.c` | 450 | 2 % |
| `audio.c` | 21 | 0 % |
| `board.c` | 306 | 0 % |
| `netscan.c` | 252 | 0 % |
| `record.c` | 78 | 0 % |
| `rtl_tcp.c` | 139 | 0 % |
| `web.c` | 447 | 0 % |
| **all, without test files** | **4753** | **57 %** |

Lines as counted by gcov. `util.h` and `pulses.h` are headers with code. Coverage states that a line was executed, not that its result was
checked. `voice.c` was built without mbelib-neo, so its actual decoder is not part of the count.

Reproduce it in a copy, because gcov leaves files behind:

```sh
cp -r src /tmp/cov && cd /tmp/cov
gcc -O1 --coverage -o sdr *.c -lm -pthread
./sdr --test
gcov -n sdr-*.gcda
```

## What is not tested

- **The firmware**, except `pulses.h`, which the self-tests share, and the table in `tuning.h`. `zoom.h` could be tested in the same way.
  `main.c`, `radio.c` and `nets.c` need a board.
- **Zoom, Wi-Fi, Bluetooth and ADS-B over USB.** The simulated board does not send them.
- **The behavior of the web page**, except the syntax of its script.
- **Real signals.** There are no recordings in the repository. What was received off the air is listed in [Decoders](decoders.md#overview).

Known weakness: in simulations, approx. 1 % of DMR calls lose the name or more, also without much noise. In the original as well. The cause
is not known.

## Next steps, by value

1. Write a synthetic signal to a recording, replay it with `-R`, compare the message.
2. Extend the simulated board by zoom, Wi-Fi and Bluetooth packets, and raw captures.
3. Feed random and damaged packets to `netscan.c` and `wifi.c`, built with `-fsanitize=address,undefined`.
4. A short list of manual checks with a board: Xtal 2240, one retune across each range limit, a sweep, a recording.
