# Test coverage

State of the tests at the start of this fork: code of commit `e201b8a`, measured on 31 December 2026 with gcc 13.3 on Ubuntu 24.04.

## Running the tests

```sh
cd src
./run --test
```

Requires no board and takes approx. 20 s. The exit status is 0 and the last line `all passed` if there is no error. The tests generate
signals, add noise and compare the decoded result.

## What is tested

49 checks, all passed:

| Area | Checks | Content |
|---|---:|---|
| Demodulator | 12 | tone, level and SNR in AM, FM, NFM, USB, LSB, CW; rejection of the adjacent channel or opposite sideband |
| ADS-B | 5 | noise only, messages at 24, 16 and 13 dB SNR, decoded fields |
| Generic FSK | 5 | four packet formats, false packets in noise |
| POCSAG | 6 | three baud rates with bit errors, numeric and tone-only messages, noise only |
| DMR | 9 | calls, text, positions, weak signal, repeater, noise only, deinterleaver for voice |
| APRS | 6 | plain, timed, compressed and Mic-E positions, message, noise only |
| 802.11 | 5 | block ack, VHT header, truncated beacon, frame of the chip, noise only |
| Remote ID | 1 | synthetic packets |

## Line coverage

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

- **Web server, USB link, network scan, recording, `rtl_tcp` server and audio files:** 0 %. These parts read data from the network, the
  board and files.
- **The firmware**, except `pulses.h`, which the host tests share. `zoom.h` could be tested in the same way. `main.c`, `radio.c` and
  `nets.c` need a board.
- **The table in `tuning.h`.** An error in an LO ratio or in the IF is not detected: the tests still pass.
- **The dispatcher in `decoders.c`:** the tests call each decoder directly.
- **The web page and the band plan.**
- **Real signals.** There are no recordings in the repository. What was received off the air is listed in [Decoders](decoders.md#overview).

## Next steps, by value

1. Smoke test of the web server without a board: files, JSON, rejection of foreign requests.
2. A simulated board on a pseudo terminal. It covers `board.c`, `rtl_tcp.c`, recording and most of `sdr.c`.
3. Consistency of `tuning.h`: `HOPS` is the sum of all sections, each n is possible with its divider bit, PLL within limits.
4. Write a synthetic signal to a recording, replay it with `-R`, compare the message.
5. Feed random and damaged packets to `netscan.c` and `wifi.c`, built with `-fsanitize=address,undefined`.
6. A short list of manual checks with a board: Xtal 2240, one retune across each range limit, a sweep, a recording.
