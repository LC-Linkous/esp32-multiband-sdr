/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Detection and extraction of Mode S and ADS-B transmissions (1090 MHz) from
 * samples at 16 MS/s. Used by the firmware and by the self-test of the host
 * program.
 *
 * The preamble consists of pulses of 0.5 us at 0, 1, 3.5 and 4.5 us. It is
 * followed by 56 or 112 bits of 1 us each, starting at 8 us. A pulse in the
 * first half of a bit is a 1, in the second half a 0.
 */
#ifndef _PULSES_H
#define _PULSES_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Placement in RAM and forced inlining are relevant for the firmware only. */
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif

#ifndef __always_inline
#define __always_inline inline
#endif

/*
 * Values at 2 MS/s: 2 before the preamble, 240 for the longest message (120 us)
 * and 2 after it.
 */
#define PIECE 244
#define PIECE_MAGIC 0x31534441 /* "ADS1" */

/**
 * struct piece - section with a possible transmission, USB format
 * @magic: PIECE_MAGIC
 * @at: time of the first pulse, 0.5 us
 * @level: mean power of the preamble pulses, 0: keepalive without transmission
 * @noise: mean noise power
 * @load: CPU load, percent
 * @gain: gain index in use
 * @gaps: discontinuities in the capture since the start
 * @lost: sections dropped since the start because the USB queue was full
 * @p: power over time, scaled so that 64 corresponds to @level, or to @noise in
 *     a keepalive
 */
struct piece {
	uint32_t magic;
	uint32_t at;
	uint32_t level;
	uint32_t noise;
	uint8_t load;
	uint8_t gain;
	uint8_t gaps;
	uint8_t lost;
	uint8_t p[PIECE];
};

/* New values per block, and old ones kept for sections across two blocks. */
#define PBLOCK 512
#define PKEEP (PIECE + 4)

static uint32_t pw[PKEEP + PBLOCK];
/* Per group of 4 values: nonzero if any of them exceeds the limit. */
static uint8_t ploud[(PKEEP + PBLOCK) / 4];
static int npw;
static uint32_t pnoise; /* mean noise power, times 16 */
static uint32_t ptime;
static uint32_t plimit;

static void pulses_reset(void)
{
	memset(pw, 0, sizeof(pw));
	memset(ploud, 0, sizeof(ploud));
	npw = 0;
	pnoise = 0;
	ptime = 0;
	plimit = ~0u;
}

/**
 * pulses_add32() - convert 32 samples to 4 power values
 * @x: samples in the format of the capture unit
 *
 * Mixes by fs/4 and sums blocks of 8 samples. See add8() in main.c for the
 * addition of I and Q in one word.
 */
static __always_inline void pulses_add32(const uint32_t *x)
{
	uint32_t *o = pw + PKEEP + npw;
	const uint32_t limit = plimit;
	uint32_t loud = 0;

#pragma GCC unroll 4
	for (int k = 0; k < 4; k++, x += 8) {
		const uint32_t a = x[0] - x[2] + x[4] - x[6];
		const uint32_t b = x[1] - x[3] + x[5] - x[7];
		const int32_t r = (int32_t)(((a << 10) - b) << 12) >> 22;
		const int32_t i = (int32_t)((a + (b << 10)) << 12) >> 22;
		const uint32_t p = r * r + i * i;

		o[k] = p;
		loud |= p > limit;
	}
	ploud[(PKEEP + npw) / 4] = loud;
	npw += 4;
}

/**
 * pulses_cut() - copy PIECE power values, scaled to 8 bits
 * @f: destination
 * @p: first power value
 * @one: power that is scaled to 64
 */
static void IRAM_ATTR pulses_cut(struct piece *f, const uint32_t *p,
				 uint32_t one)
{
	uint32_t m, top;

	if (!one)
		one = 1;
	m = (64u << 14) / one;
	top = 4 * one;
	for (int i = 0; i < PIECE; i++) {
		/* Comparing with top also limits the product to 32 bits. */
		const uint32_t v = p[i] >= top ? 255 : p[i] * m >> 14;

		f->p[i] = v > 255 ? 255 : v;
	}
}

/* Sum of the 4 pulse positions of a preamble that starts at p. */
static __always_inline uint32_t pulses_sum(const uint32_t *p)
{
	return p[0] + p[2] + p[7] + p[9];
}

/* Check for a preamble that starts at p. */
static __always_inline bool pulses_start(const uint32_t *p, uint32_t limit)
{
	uint32_t s;

	if (p[0] <= limit || p[2] <= limit || p[7] <= limit || p[9] <= limit)
		return false;
	s = pulses_sum(p);
	/* Mean between and after the pulses: below half the level. */
	if (p[4] + p[5] + p[6] + p[11] + p[12] + p[13] + p[14] + p[15] >= s)
		return false;
	/* If adjacent positions match as well, use the maximum. */
	return pulses_sum(p + 1) <= s && pulses_sum(p - 1) < s;
}

/*
 * Track the noise power. Only the eighth of the block with the lowest power is
 * used, which excludes transmissions.
 */
static __always_inline void pulses_follow_noise(void)
{
	uint32_t low = ~0u;

	for (int g = 0; g < PBLOCK; g += PBLOCK / 8) {
		uint32_t sum = 0;

		for (int i = 0; i < PBLOCK / 8; i += 4)
			sum += pw[PKEEP + g + i];
		if (sum < low)
			low = sum;
	}
	/*
	 * The minimum of 8 is approx. 2/3 of the mean and is scaled by 1.5. The
	 * sum of 16 values is 16 times the mean power, the unit of pnoise.
	 */
	low += low / 2;
	if (!pnoise)
		pnoise = low;
	pnoise += ((int32_t)low - (int32_t)pnoise) / 16;
	plimit = pnoise * 3 / 16 + 4;
}

/**
 * pulses_scan() - search a full block for preambles
 * @f: section to fill in
 * @out: called for each match, and approx. 10 times per second as a keepalive
 *
 * The search of a block ends after the group that contains the 4th match.
 */
static void IRAM_ATTR pulses_scan(struct piece *f, void (*out)(void))
{
	const uint32_t limit = plimit;
	int found = 0;

	for (int c = 1; c <= PBLOCK / 4 && found < 4; c++) {
		const uint32_t *p = pw + 4 * c;
		const uint32_t *end = p + 4;

		if (!ploud[c])
			continue;
		for (; p < end; p++) {
			if (!pulses_start(p, limit))
				continue;
			f->at = ptime + (uint32_t)(p - pw);
			f->level = pulses_sum(p) / 4;
			f->noise = pnoise / 16;
			pulses_cut(f, p - 2, f->level);
			out();
			found++;
		}
	}

	pulses_follow_noise();
	ptime += PBLOCK;
	if (ptime % (PBLOCK * 400) == 0) {
		f->at = ptime;
		f->level = 0;
		f->noise = pnoise / 16;
		pulses_cut(f, pw, f->noise);
		out();
	}

	memcpy(pw, pw + PBLOCK, PKEEP * sizeof(*pw));
	memcpy(ploud, ploud + PBLOCK / 4, PKEEP / 4);
	npw = 0;
}

#endif /* _PULSES_H */
