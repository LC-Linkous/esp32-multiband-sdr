/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Receiver control: PLL, LO divider, gain, low-pass and capture unit.
 *
 * The hardware is undocumented. Capture source, clocks and bank ownership are
 * based on https://github.com/ESPARGOS/esp-sdr (docs/how-it-works.md), the
 * divider bit on eSpDR, the rest on disassembly of the PHY library and on
 * measurements.
 */
#ifndef _RADIO_H
#define _RADIO_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/cdefs.h>
#include "esp_err.h"
#include "soc/soc.h"

/*
 * The capture unit writes samples to one of two SRAM banks, used as a ring
 * buffer. Each sample is a 32-bit word: I in bits 0-9, Q in bits 10-19, gain
 * index in bits 20-27.
 */
#define RING 16384 /* samples per bank, a power of two */
#define BANK_ADDR(b) (0x40820000 + (b) * 0x20000)

/* Values for radio_rate. */
#define RATE_16M (3u << 15)
#define RATE_80M 0u

#define RADIO_POSITION 0x600a9008

/* Storage rate: RATE_16M, or RATE_80M for sweeps and experiments. */
extern uint32_t radio_rate;

esp_err_t radio_init(void);
void radio_tune(uint32_t pll_khz, bool divider, int gain);
void radio_wide(void);
void radio_hop(uint32_t pll_khz, bool divider);
void radio_wifi(void);
int radio_max_gain(void);
void radio_gain(int gain);
void radio_start(int bank);
void radio_bank(int bank);
void radio_stop(void);

/* Index of the next sample in the bank. */
static __always_inline uint32_t radio_pos(void)
{
	return REG_READ(RADIO_POSITION) & (RING - 1);
}

/* Read a word of a bank that may be written by hardware. The index wraps. */
static __always_inline uint32_t bank_read(int bank, uint32_t at)
{
	return REG_READ(BANK_ADDR(bank) + (at & (RING - 1)) * 4);
}

static __always_inline void bank_write(int bank, uint32_t at, uint32_t value)
{
	REG_WRITE(BANK_ADDR(bank) + (at & (RING - 1)) * 4, value);
}

/* Access a bank as normal memory, after the capture unit has left it. */
static __always_inline const uint32_t *bank_samples(int bank)
{
	return (const uint32_t *)BANK_ADDR(bank);
}

/* Functions of the closed-source PHY library and the ROM. */
void chip_v7_set_chan(unsigned int mhz, unsigned int mode);
void phy_set_freq(unsigned int mhz, int offset_khz);
void ram_stop_tx_tone(unsigned int on);
void pbus_workmode(void);
void rom_pbus_xpd_tx_off(void);
void ram_pbus_xpd_rx_on(unsigned int on);
void set_rxclk_en(unsigned int on);
unsigned int rom_chip_i2c_readReg(unsigned int block, unsigned int host,
				  unsigned int reg);
void rom_chip_i2c_writeReg(unsigned int block, unsigned int host,
			   unsigned int reg, unsigned int value);

#endif /* _RADIO_H */
