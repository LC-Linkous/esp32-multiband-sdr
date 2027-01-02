# Oscillator theory

How a 2.4 GHz chip receives 363 to 7321 MHz. The facts come from the [technical report](findings.html) of the original project, from
`src/firmware/main/tuning.h` and `radio.c`. Levels marked "ideal" are calculated here from the model.

**The clock scheme is inferred, not documented by Espressif.** It matches all ratios that were measured, on a single board.

## 1. Direct conversion

A receiver multiplies the antenna signal by a local oscillator (LO). A signal at `f` appears at `f - LO`. The ESP32-C6 converts
directly to baseband, with two mixers 90 degrees apart (I and Q), so that signals above and below the LO can be told apart.

```
antenna -> LNA -> mixer (I, Q) -> low-pass -> ADC, 80 MS/s
                    ^
        PLL -> LO dividers
```

To receive another frequency, change the LO. The PLL alone does not reach far: it locks from approx. 2141 to 2931 MHz. The firmware
uses 2150 to 2930 MHz. The rest of the range comes from the path between the PLL and the mixer.

## 2. Two clocks instead of one

In the model, the mixer is driven by two clocks, both derived from the PLL:

| Clock | Frequency | Set by |
|---|---|---|
| first | 4/6 of the PLL | fixed |
| second | 2/6 or 1/6 of the PLL | divider bit: block `0x62`, register 16, bit 3 |

The LO is their sum:

- **Divider bit 0**, the default: 4/6 + 2/6 = **6/6**. This is normal Wi-Fi operation.
- **Divider bit 1**: 4/6 + 1/6 = **5/6**. This opens 1800 to 2206 MHz.

eSpDR found this bit. The original project measured the ratio with the 40 MHz crystal, whose harmonics leak into the receiver at known
frequencies. With the PLL stepped by 1 MHz, they move through the baseband by 1.000 MHz with the bit clear and by 0.833 MHz with it set.

## 3. Harmonics give the other ratios

Both clocks are square waves. A square wave contains odd harmonics, with the amplitude 1/k for harmonic k. In quadrature, successive
odd harmonics rotate in opposite directions, written here as a sign:

```
1, -3, 5, -7, 9, -11, 13, -15 ...
```

Take any `a` for the first clock and any `b` for the second. Each pair is one more LO, in sixths of the PLL frequency:

| Divider bit | LO ratio n | Values that occur |
|---|---|---|
| 1 | n = 4a + b | ... -15, -11, -7, -3, **1**, **5**, 9, 13 ... |
| 0 | n = 4a + 2b | ... -10, -2, **6**, 14 ... |

The sequence contains only numbers of the form 4m + 1. Therefore n is of the form 4m + 1 with the bit set, and 8m + 6 with it clear.
That is why the tuning table has 1/6 and 5/6 but no 3/6 without inversion, and why no ratio appears with both signs.

A negative n means that the spectrum is mirrored. The host corrects this by negating Q.

### The ratios in use

`Pair` is the strongest pair (a, b). `Ideal level` is 20 log10(1/|a·b|), relative to the main response.

| Range, MHz | n | Bit | Pair | Ideal level | External signals received |
|---|---:|:---:|---|---:|---|
| 363-492 | 1 | 1 | 1, -3 | -9.5 dB | yes |
| 713-972 | -2 | 0 | 1, -3 | -9.5 dB | no |
| 1071-1461 | -3 | 1 | 1, -7 | -16.9 dB | no |
| 1800-2206 | 5 | 1 | 1, 1 | 0 dB | yes |
| 2206-2934 | 6 | 0 | 1, 1 | 0 dB | yes |
| 2934-3414 | -7 | 1 | 1, -11 | -20.8 dB | no |
| 3414-4399 | 9 | 1 | 1, 5 | -14.0 dB | no |
| 4399-4879 | -10 | 0 | -3, 1 | -9.5 dB | no |
| 4879-5367 | -11 | 1 | -3, 1 | -9.5 dB | yes, transmitter close to the board |
| 5367-6347 | 13 | 1 | 1, 9 | -19.1 dB | no |
| 6347-6832 | 14 | 0 | 1, 5 | -14.0 dB | no |
| 6832-7321 | -15 | 1 | -3, -3 | -19.1 dB | no |

**Do not read the ideal level as sensitivity.** Several pairs can yield the same n and add up, and real clocks are not ideal. The
measured loss is higher: 13 to 24 dB at 1/6, approx. 28 dB at 2/6. The antenna and the LNA are also built for 2.4 GHz.

Whether further ratios exist, below 1/6 in particular, is the question of the [register search](register-search.md).

## 4. Calculating the PLL frequency

The wanted signal is not placed at 0 Hz, where the DC offset of the receiver is, but 4 MHz beside the LO:

```
LO  = f - 4 MHz      for n > 0
LO  = f + 4 MHz      for n < 0
PLL = LO × 6 / |n|   must be within 2150 to 2930 MHz
```

| Signal | n | LO, MHz | PLL, MHz |
|---|---:|---:|---:|
| PMR446 channel 7, 446.081 MHz | 1 | 442.081 | 2652.486 |
| LTE band 3, 1842.5 MHz | 5 | 1838.5 | 2206.200 |
| crystal harmonic, 2440 MHz | 6 | 2436 | 2436.000 |
| Wi-Fi channels 36 and 40, 5190 MHz | -11 | 5194 | 2833.091 |

The limits of the table in section 3 follow from the PLL limits. For n = 1: 2150/6 + 4 = 362.3 MHz and 2930/6 + 4 = 492.3 MHz.
Between the ranges are gaps that no ratio covers: below 363, 492 to 713, 972 to 1071 and 1461 to 1800 MHz.

The host adds an LO offset of 25 kHz by default (`-o`), which keeps the remaining DC spike off the tuned frequency.

## 5. All ratios are active at once

The divider bit selects a set of ratios, not a single one. Tuned to 446.081 MHz, the PLL is at 2652.486 MHz, and the receiver also hears:

| n | 1 | -3 | 5 | -7 | 9 | -11 |
|---|---:|---:|---:|---:|---:|---:|
| MHz | **446.1** | 1322.2 | 2214.4 | 3090.6 | 3982.7 | 4858.9 |

The unwanted response at 5/6 is stronger than the wanted one at 1/6. A signal near 2214 MHz thus appears at 446 MHz. The software
handles this in two ways:

- **Spurious signal test:** shift the LO. A signal received through the intended ratio stays at its frequency, all others move,
  because their n differs.
- **Sweeps** outside 1800 to 2934 MHz use up to five LO settings per section and keep the minimum of each bin.

## 6. Tuning sequence

`radio_tune()` in `radio.c`:

1. Clear the divider bit. The calibration and the PLL lock require this.
2. `chip_v7_set_chan(2412, 0)`: calibration on a Wi-Fi channel, by Espressif's PHY library.
3. `phy_set_freq(MHz, kHz)`: any PLL frequency, not only Wi-Fi channels.
4. Transmitter off, receiver on.
5. Set the low-pass to approx. 15 MHz and the gain.
6. Write the divider bit for the wanted ratio, wait 3 ms.

`radio_hop()` is the short version for sweeps: steps 1, 3 and 6, with a wait of 0.3 ms.

## 7. Crystal error

The PLL is a multiple of the 40 MHz crystal, so its relative error applies to every receive frequency. 1 ppm is 0.43 kHz at 433 MHz and
2.4 kHz at 2.4 GHz. The original board needed `-p -9.9`. With a XIAO, a handheld radio at 445 to 449 MHz appeared 2.0 to 2.5 kHz too high, which is an error of -5 ppm. To correct it, press *Calibrate* on the page while a transmitter with a known frequency is received. The correction is kept in `crystal.txt` next to the program. Or start the program with `-p -5`. To measure yours, tune to a crystal-independent signal of known frequency: the
harmonics of the on-board crystal shift together with the error and do not reveal it.

## Sources

- [Technical report](findings.html), sections 3 to 6, 13 and 14: model, measurements, registers
- [esp-sdr](https://github.com/ESPARGOS/esp-sdr): capture unit and most PHY library calls
- [eSpDR](https://github.com/h0m3us3r/eSpDR): divider bit and 5/6 ratio
