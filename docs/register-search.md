# Register search: is there a way below 363 MHz?

**Question:** can the firmware make the ESP32-C6 receive 144 to 148 MHz, or even FM radio, without additional hardware?

**Answer so far:** no. A search of 10 623 register settings on a XIAO ESP32-C6 found no new ratio, see [Results](#results). This page says what was
tried, and how to repeat it with your own board.

## Why it stops at 363 MHz

The receive frequency is a multiple of 1/6 of the PLL, see [Oscillator theory](oscillator-theory.md). The PLL locks from approx. 2141 MHz, so 1/6
ends at 363 MHz. For 144 to 148 MHz at 1/6, it would have to run at approx. 860 MHz.

The 1/6 comes from a divider. Bit 3 of register 16 in block `0x62` switches it between 2 and 4. If a larger divisor existed, the same calculation
gives:

| Divisor | Ratio | Range, MHz | |
|---:|---:|---|---|
| 4 | 1/6 | 363-492 | in use |
| 8 | 1/12 | 183-248 | |
| **12** | **1/18** | **123-167** | would include 144-148 |
| 16 | 1/24 | 94-126 | would include a part of FM radio |

The report gives the range of the LO instead, which is 4 MHz lower. These are calculated. There is no sign yet that one of them exists. Powers of two are the most common divisors, and 8 and 16 both miss 144 MHz.

## What the original project has excluded

From its [report](findings.html), section 14, all on one board:

| Approach | Result |
|---|---|
| PLL below its range | no lock at 2130.7 MHz and below |
| A path around the mixer | no setting of the switches opens one |
| Other divider bits | 24 bits in registers 16 to 18, inverted one at a time: no further ratio |
| Analog test output | too slow for radio signals |
| Clock output to a pin | does not exist on this chip |

It did not search combinations of these bits, and the other registers of the block. This is what the search below adds.

## Search with your board

```powershell
windows\register-search.bat         # Windows
```
```sh
scripts/register-search.sh          # macOS and Linux
```

Close the receiver program first. No new firmware and no antenna are required. It measures in this order, the most likely settings first:

1. Every single bit of registers 0 to 31 that can be changed, and its effect.
2. Two and three bits at once in registers 16 to 18.
3. All values of each register.
4. Two bits in two different registers.

On a XIAO ESP32-C6, it took 32 minutes. The window shows the time left. **Ctrl+C** ends it at any time and
still writes the report `esp32-registers-….txt`. Please send it, [also if nothing was found](https://github.com/LC-Linkous/esp32-multiband-sdr/issues).

If the window asks for it, unplug the board, wait 2 seconds, and plug it in again. The search goes on and leaves out the setting that caused it. Also
unplug the board once at the end: this resets all registers.

**Risk:** these registers are not documented. The search writes only to the block of the oscillator, and sets the bandwidth as the firmware does. It
stays away from the blocks for the supply voltages and the clock of the processor, and keeps the transmitter off. Damage is unlikely, but nobody can
rule it out. Use a board that you could replace.

## How it works

The 40 MHz crystal of the board is received at every multiple of 40 MHz. The PLL and the ADC use the same crystal. With an LO ratio *r*, its lines
are therefore exactly at *k* · 40 MHz - *r* · PLL, without an error of the crystal.

- Each setting is measured once, with the PLL at 2219.3 MHz and a width of 80 MHz.
- If lines appear that were not there before, it measures again, then at up to 10 PLL frequencies. The ratio follows from how the lines move. At
  least 7 of 10 must agree.
- At the start, it has to find the known ratios 6/6 and 5/6 in the same way. Otherwise it ends. It also says whether it sees the weak ratio 1/6.
- After every 16 settings, it checks that the receiver works normally, and tunes it again if not.

*"The crystal is received"* means that both lines of a ratio were seen, 40 MHz apart. *"One line only"* can also be the divided clock itself, leaking
into the ADC. That would still show a new divisor, but not reception.

**What it cannot show:** that there is no way at all. It does not try all combinations: 96 bits can be changed. It also misses a ratio at which
the crystal is too weak. And a ratio that it finds still has to receive a real signal from outside.

**How well it would find a divisor:** a different divisor also moves the main LO, which is strong: from 5/6 to 13/18 with a divisor of 12. Tested with
a simulated board that has the crystal levels of the real one (26 dB at the main ratio). Hidden divisors of 8, 12 and 16 were found in 9 of 9 runs, by
their strong ratios. The low ratio itself, 1/18 for example, was too weak to be seen. With none hidden, nothing was found in 3 of 3 runs.

## Results

| Date | Board | Settings | Result |
|---|---|---|---|
| 1 January 2027 | XIAO ESP32-C6, firmware v0.6.0, by LC Linkous | 10 623, complete | no new ratio |

It found the known ratios 6/6, 5/6, 1/6, 3/6 and 7/6 without an antenna, 11 to 26 dB above the noise. 1139 settings had lines that were not there
before, but none of them moved like an LO ratio. The board never had to be unplugged.

### What the registers of block 0x62 do

Measured in this search, on one board. The function comes from the [report](findings.html) of the original project, section 13, where it is given.

| Register | Value | Can be changed | Effect of single bits |
|---:|---|---|---|
| 0 | `68` | yes | bit 5: the crystal line disappears, other lines appear. Starts the search of the VCO |
| 1 | `2c` | yes | bits 4 to 7: the same. Manual capacitor step |
| 2 | `9c` | yes | bit 4: the same. Highest bit of this step |
| 3 | `61` | yes | bit 6: no crystal line, 13 to 17 dB more noise. Function unknown |
| 4 | `28` | yes | none |
| 5, 6, 7 | `2c 0c 07` | no | status, 5 and 7: capacitor step found |
| 8 to 11 | `80 f0 a0 44` | yes | none |
| 12, 14 | `01 14` | no | status |
| 15 | `74` | yes | none |
| 16 | `07` | yes | bit 0: no reception. Bit 1: no reception, 18 to 21 dB more noise. Bit 3: the divider. Others: none |
| 17 | `74` | **no** | |
| 18 | `60` | yes | none |
| 13, 19 to 31 | `00` | no | |
| 32 to 50 | as 0 to 18 | not tested | probably the same registers again |

*None* means no change of the crystal line by more than 6 dB, or of the noise by more than 3 dB. Some settings of other bits had additional lines
once. They did not fit a ratio either.

Register 17 cannot be changed. The original project counted it among its 24 bits, so that 16 of them were really tested there, if its chip behaves
the same.

### What is left

- Registers 16 and 18 have 14 bits that do not stop the reception. All 16 384 combinations of them would take approx. 50 minutes. The search has done
  those with up to three bits, and all values of each register alone.
- Settings with three or more bits in different other registers.
- Divisors that need something outside of this block.

## Without the registers

An external converter shifts the signal up, for example by 2220 MHz: 144 to 148 MHz then arrive at 2364 to 2368 MHz, where the receiver is most
sensitive.
