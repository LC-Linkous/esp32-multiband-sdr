# Decoders and their sources

What each decoder does, where its code is, and which document describes the protocol. All paths are relative to `src/`.

**Evidence** states what was tested by the original project: *off the air* with real transmitters, *synthetic* with generated signals
only. Encrypted content is not decrypted.

## Overview

| Protocol | Code | Runs on | Specification | Evidence |
|---|---|---|---|---|
| DMR | `dmr.c`, `dmr_data.c`, `dmr_fec.c` | host | ETSI TS 102 361-1, -3, -4 | off the air; positions synthetic |
| DMR voice | `voice.c` | host | none in the code; AMBE+2 by mbelib-neo | off the air |
| APRS | `aprs.c` | host | AX.25, APRS 1.0.1 | synthetic |
| POCSAG | `pocsag.c` | host | ITU-R M.584 | synthetic |
| Generic FSK | `fsk.c` | host | none, blind detection | synthetic |
| ADS-B, Mode S | `firmware/main/pulses.h`, `adsb.c` | board and host | Mode S, 1090 MHz extended squitter | synthetic |
| 802.11, 2.4 GHz | `firmware/main/nets.c`, `wifi.c`, `netscan.c` | chip, then host | IEEE 802.11 | off the air |
| 802.11, 5 GHz | `wifi.c` | host | IEEE 802.11, clause 17 | control frames and 802.11ac headers off the air |
| Bluetooth LE | `firmware/main/nets.c`, `netscan.c` | chip, then host | Bluetooth Core | off the air |
| Remote ID | `remote_id.c` | host | ASTM F3411, ASD-STAN EN 4709-002 | synthetic |

## Three paths from the board

```
100 kS/s I/Q    -> decoders_feed() -> FSK, POCSAG, DMR, APRS     web mode and -R
raw 0.2 ms      -> wifi_decode()   -> 802.11 at 5 GHz            on request
packets, pulses -> netscan, wifi_packet(), adsb                  on request
```

`decoders.c` passes every block of I/Q samples to the four narrowband decoders, whatever the selected demodulation (AM, FM ...). In live
reception this happens only with `./run web`, not in the terminal. FSK searches the full 100 kHz, the others only the tuned
frequency. `channel.c` is their shared channel filter and FM discriminator. Results go to the packet log in `packets.c`, from where the
web page reads them.

## Narrowband decoders

### DMR

4FSK at 4800 symbols/s, two time slots of 30 ms. The receiver correlates with the sync words, then decodes calls, talker aliases,
positions and data. `dmr_fec.c` has the error correction of annex B of TS 102 361-1. Data blocks often hold an IPv4/UDP packet whose
content depends on the manufacturer, so `dmr_data.c` searches it for text and for positions: NMEA text, binary NMEA (TS 102 361-4,
table B.7) and the short location report (ETSI TS 100 392-18-1).

**Voice** needs the external library [mbelib-neo](https://github.com/arancormonk/mbelib-neo) in `src/mbelib`, see the
[software reference](../src/README.md#voice-in-dmr-calls-optional). Without it, the functions in `voice.c` are stubs. The codec may be
covered by patents in some countries.

### APRS

Audio FSK with 1200 and 2200 Hz at 1200 baud on an FM carrier, carrying AX.25 frames. Several receivers with different tone weights run in
parallel, as the tone levels depend on the transmitter. Decodes plain, compressed and Mic-E positions, objects, items, messages and
comments. Positions with ambiguity (blanks instead of digits) are placed at the value with zeros, which can be off by up to the omitted digits.

### POCSAG

Receivers for 512, 1200 and 2400 baud in parallel. The sync codeword `7CD215D8` gives bit timing and frequency offset. A BCH (31,21) code
with parity corrects up to two bit errors per codeword of 32 bits. Messages longer than 128 codewords are cut off without a note.

### Generic FSK

Not a protocol but a detector. It finds any preamble (1010...) from 300 to 50,000 baud with an FFT over the frequency signal, and the sync
word `D391D391` at 38,400 baud by correlation. Bits are listed without interpretation, with one exception: packets in the format of the
TI CC11xx chips are dewhitened (PN9) and their CRC-16 (polynomial `8005`, initial value `FFFF`) is checked.

## Wideband decoders

### ADS-B and Mode S

The only decoder that is split between board and host. `pulses.h` detects the preamble on the chip at 2 MS/s and transfers only the
matching sections of 120 µs. `adsb.c` demodulates the bits, checks the 24-bit parity and keeps the list of aircraft, with positions from
CPR pairs. In the self-test, 92 % of the messages are decoded at an SNR of 16 dB, and 62 % at 13 dB. No aircraft has been received.
1090 MHz uses the LO ratio 3/6, one of the weak ones, see [Oscillator theory](oscillator-theory.md#the-ratios-in-use).

### 802.11 at 2.4 GHz

The chip decodes the frames itself, in promiscuous mode. Of data frames only the first 24 bytes, the MAC header, leave the board. The host
parses the frames.

### 802.11 at 5 GHz

The chip cannot decode here: reception through 11/6 mirrors the spectrum. The board sends raw captures of 0.2 ms at 80 MS/s, and `wifi.c`
is a complete OFDM receiver: synchronization, channel estimation, demodulation, Viterbi decoder, FCS. Control frames are sent as copies
on adjacent 20 MHz channels; three of them are combined. For 802.11n and ac only the PHY header is decoded, for 802.11ax only the
duration. Approx. 12 captures per second see 1 in 400 frames.

### Bluetooth LE

The controller of the chip receives advertising packets by passive scanning. The host lists the devices. Bluetooth Classic is not decoded
and only counts as channel activity.

### Remote ID

Drone identification, carried in Bluetooth LE advertisements and in Wi-Fi beacons or NAN action frames. Messages of 25 bytes: ID, location,
self ID, system and operator ID. No drone has been received yet.

## Analog modes

AM, FM, NFM, USB, LSB and CW are in `demod.c`: channel filter, demodulator, resampling from 100 to 48 kHz.

## References

*Named in the code* means that the original author cites the document in a comment. The others were added for this fork: they describe the
protocol, but the code does not say what it was written from.

| Document | Named in the code | Access |
|---|:---:|---|
| ETSI TS 102 361-1, DMR air interface | yes | [V1.2.1](https://www.etsi.org/deliver/etsi_ts/102300_102399/10236101/01.02.01_60/ts_10236101v010201p.pdf) (2006), newer versions at etsi.org |
| ETSI TS 102 361-3 and -4, DMR data and trunking | yes | etsi.org |
| ETSI TS 100 392-18-1, location information protocol | yes | etsi.org |
| ITU-R M.584, POCSAG | yes | itu.int |
| IEEE 802.11, clause 17, OFDM PHY | yes | ieee.org |
| ASTM F3411 and ASD-STAN EN 4709-002, Remote ID | yes | for purchase |
| APRS Protocol Reference 1.0.1 | no | [PDF](https://hamwaves.com/prs/doc/2000.aprs.1.01.pdf) |
| J. Sun, *The 1090 Megahertz Riddle*, Mode S and ADS-B | no | [mode-s.org](https://mode-s.org), open access |

`dmr_data.c` cites part 3 and part 4 without a version. When you change a decoder, cite the document, version and clause.

## Adding a narrowband decoder

1. Create `src/NAME.c` and `NAME.h` with `NAME_feed()`, `NAME_reset()` and `NAME_test()`. `pocsag.c` is a good model.
2. Call them in `decoders.c`.
3. Log results through `packets.h`. **Received data is untrusted:** check every length, and reject `nan` and `inf` in numbers.
4. Test with a synthetic signal, and with noise to count false packets.
5. Add it to this page and state the evidence.
