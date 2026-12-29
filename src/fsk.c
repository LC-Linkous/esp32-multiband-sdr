// SPDX-License-Identifier: GPL-3.0-only
/*
 * Generic FSK packet receiver: blind detection, raw bits go to the packet log.
 *
 * The samples are converted to instantaneous frequency, all further processing
 * uses that. A packet starts with a preamble (1010...), often followed by a
 * known sync word. Two detectors are used:
 *
 *  - Preamble at any constant baud rate from 300 to 50000 baud. It is a tone at
 *    half the baud rate in the frequency signal and is detected with an FFT.
 *  - Sync word D391D391 at 38400 baud, by correlation. Its sensitivity is
 *    slightly higher.
 *
 * Two receivers run in parallel: one on the full 100 kHz, one on a channel of
 * +/- 9 kHz around the tuned frequency, for slow and weak signals.
 */
#include <complex.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "channel.h"
#include "demod.h"
#include "fsk.h"
#include "packets.h"
#include "util.h"

#define FSK_KEEP 524288 /* samples, 5.2 s */
#define FSK_BITS 1300 /* maximum per packet */
#define FSK_BITS_SLOW 700 /* the same, at 8 samples per bit and more */

#define FSK_WINDOWS 4 /* FFT sizes */
#define FSK_WINDOW_MAX 4096

#define SYNC_WORD 0xd391d391u
#define SYNC_BAUD 38400.
#define PATTERN_BITS 48 /* 16 of preamble, 32 of sync word */
#define PATTERN 126 /* PATTERN_BITS in samples, rounded up */

#define PAGER_NEAR 5 /* kHz from the tuned frequency, handled by pocsag.c */

#define PREAMBLE_KNOWN 24 /* bits required before a known sync word */
#define PREAMBLE_ALONE 31 /* bits required otherwise, noise can yield 24 */

/**
 * struct fsk_found - detected start of a packet
 * @on: a packet is pending
 * @sync: detected by the sync word, not by the preamble
 * @t: center of a bit, in samples. With @sync: of the first sync word bit
 * @clock: samples per bit
 * @mid: center between the two tones, Hz
 * @dev: deviation from @mid to one tone, Hz
 */
struct fsk_found {
	bool on;
	bool sync;
	double t;
	double clock;
	double mid;
	double dev;
};

/**
 * struct fsk - one receiver
 * @channel: input filter and frequency discriminator
 * @n: samples in @freq
 * @from: samples before this index are not searched again
 * @next: start of the next window, for each FFT size
 * @corr: next index of the sync word correlation
 * @freq: instantaneous frequency, Hz, one value per sample
 * @found: pending packet, read once it is completely received
 */
struct fsk {
	struct channel channel;
	int n;
	int from;
	int next[FSK_WINDOWS];
	int corr;
	float freq[FSK_KEEP];
	struct fsk_found found;
};

/**
 * struct fsk_row - sliced bits of a packet
 * @bit: one bit per element, 0 or 1
 * @n: number of bits
 * @good: number of bits before the signal turns into noise
 */
struct fsk_row {
	uint8_t bit[FSK_BITS];
	int n;
	int good;
};

/**
 * struct fsk_start - start of the data
 * @name: name of the sync word, NULL: unknown
 * @flip: inverted polarity
 * @bit: index of the first data bit
 * @preamble: length of the preamble, bits
 */
struct fsk_start {
	const char *name;
	bool flip;
	int bit;
	int preamble;
};

struct sync_word {
	uint32_t word;
	int bits;
	const char *name;
};

static const char pager_name[] = "7CD215D8 (pager)";

static const struct sync_word sync_words[] = {
	{ SYNC_WORD, 32, "D391D391" },
	{ 0x7cd215d8, 32, pager_name },
	{ 0xd391, 16, "D391" },
	{ 0x2dd4, 16, "2DD4" },
};

static struct fsk fsk_wide;
static struct fsk fsk_narrow = { .channel.half = 9000 };

static void fsk_reset_one(struct fsk *s)
{
	s->n = 0;
	s->from = 0;
	s->corr = 0;
	s->found.on = false;
	memset(s->next, 0, sizeof(s->next));
}

/* Discard all state. Required after retuning. */
void fsk_reset(void)
{
	fsk_reset_one(&fsk_wide);
	fsk_reset_one(&fsk_narrow);
}

/* In-place radix-2 FFT. @n: a power of two. */
static void fft(complex float *x, int n)
{
	int half, i, j, b;

	/* Bit-reversed input order. */
	for (i = 1, j = 0; i < n; i++) {
		for (b = n >> 1; j & b; b >>= 1)
			j ^= b;
		j ^= b;
		if (i < j) {
			const float complex t = x[i];

			x[i] = x[j];
			x[j] = t;
		}
	}

	for (half = 1; half < n; half *= 2) {
		for (j = 0; j < half; j++) {
			const float complex w =
				cexpf(-I * (float)M_PI * j / half);

			for (i = j; i < n; i += 2 * half) {
				const float complex a = x[i];
				const float complex c = x[i + half] * w;

				x[i] = a + c;
				x[i + half] = a - c;
			}
		}
	}
}

/*
 * Bits
 */

/* Linear interpolation of the frequency at @t, in samples. */
static float freq_at(const struct fsk *s, double t)
{
	int i;

	if (t < 0)
		t = 0;
	i = (int)t;
	if (i > s->n - 2)
		i = s->n - 2;
	return s->freq[i] + (s->freq[i + 1] - s->freq[i]) * (float)(t - i);
}

/* Mean frequency over the center 50 % or 70 % of a bit. */
static float freq_of_bit(const struct fsk *s, double t, double clock)
{
	const int steps = clock < 6 ? 5 : (int)(clock * .7) | 1;
	const double part = clock < 6 ? .5 : .7;
	double sum = 0;
	int i;

	for (i = 0; i < steps; i++)
		sum += freq_at(s, t + clock * part * ((i + .5) / steps - .5));
	return sum / steps;
}

/**
 * edge_between() - locate the transition between two bits
 * @s: the receiver
 * @a: center of the first bit, samples
 * @b: center of the second bit, samples
 * @up: the second bit is a 1
 *
 * Return: time at which the frequency crosses the center, samples.
 */
static double edge_between(const struct fsk *s, double a, double b, bool up)
{
	double m;
	int i;

	for (i = 0; i < 8; i++) {
		m = (a + b) / 2;
		if ((freq_at(s, m) > s->found.mid) == up)
			b = m;
		else
			a = m;
	}
	return (a + b) / 2;
}

/**
 * fsk_slice() - slice the bits with symbol clock recovery
 * @s: the receiver, with a pending packet
 * @row: the resulting bits
 */
static void fsk_slice(const struct fsk *s, struct fsk_row *row)
{
	const double clock0 = s->found.clock;
	const float dev = s->found.dev;
	/*
	 * At high baud rates the filter smooths the bits, and the preamble does
	 * not reach the full deviation. Low baud rates yield square bits.
	 */
	const float expect = dev * (clock0 < 6 ? 1.15f : .85f);
	double t = s->found.t, clock = clock0, late;
	float v, off, bad = 0;
	int n;

	row->good = 0;
	for (n = 0; n < FSK_BITS && t + clock < s->n; n++, t += clock) {
		v = freq_of_bit(s, t, clock) - s->found.mid;
		row->bit[n] = v > 0;

		/* Noise deviates from both tones. */
		off = fabsf(fabsf(v) - expect) / dev;
		bad += ((off > 2 ? 2 : off) - bad) * .08f;
		if (!row->good && n > 20 && bad > .75f)
			row->good = n - 12;

		if (!n || row->bit[n] == row->bit[n - 1])
			continue;
		late = edge_between(s, t - clock, t, row->bit[n]) -
		       (t - clock / 2);
		t += late * .08;
		clock = clamp(clock + late * .003, clock0 * .98, clock0 * 1.02);
	}
	row->n = n;
	if (!row->good)
		row->good = n;
}

/* Number of bit errors compared to a sync word. */
static int sync_errors(const uint8_t *bit, const struct sync_word *sync,
		       bool flip)
{
	int i, wrong = 0;

	for (i = 0; i < sync->bits; i++)
		wrong += (bit[i] ^ flip) !=
			 (sync->word >> (sync->bits - 1 - i) & 1);
	return wrong;
}

/* Verify a packet that was detected by its sync word. */
static bool start_from_sync(struct fsk_row *row, struct fsk_start *start)
{
	if (sync_errors(row->bit, &sync_words[0], false) > 3)
		return false;
	start->name = sync_words[0].name;
	start->preamble = 16;
	start->bit = 32;
	if (row->good < start->bit)
		row->good = start->bit;
	return true;
}

/* Number of preamble bits before the detected position. */
static int preamble_before(const struct fsk *s, bool first)
{
	const double clock = s->found.clock;
	double t = s->found.t - clock;
	bool want = !first;
	int n = 0;

	while (n < 1000 && t > s->from &&
	       (freq_of_bit(s, t, clock) > s->found.mid) == want) {
		want = !want;
		t -= clock;
		n++;
	}
	return n;
}

/*
 * Check the density of bit transitions. Two adjacent carriers resemble an
 * endless preamble with slips, a single carrier has no transitions. Data is in
 * between.
 */
static bool looks_like_data(const struct fsk_row *row, int from)
{
	const int n = row->good - from;
	int i, turns = 0;

	for (i = from + 1; i < row->good; i++)
		turns += row->bit[i] != row->bit[i - 1];
	return turns <= n * .8 && turns >= n * .1;
}

/* Search for a known sync word near the end of the preamble. */
static void find_sync_word(const struct fsk_row *row, int end,
			   struct fsk_start *start)
{
	const struct sync_word *sync;
	unsigned int k;
	int i, flip;

	for (k = 0; k < ARRAY_SIZE(sync_words); k++) {
		sync = &sync_words[k];
		for (i = end > 6 ? end - 6 : 0;
		     i + sync->bits <= row->n && i < end + 24; i++) {
			for (flip = 0; flip < 2; flip++) {
				if (sync_errors(row->bit + i, sync, flip) >
				    (sync->bits == 32 ? 2 : 0))
					continue;
				start->name = sync->name;
				start->flip = flip;
				start->bit = i + sync->bits;
				return;
			}
		}
	}
}

/* Measure the preamble of a detected packet and locate the data after it. */
static bool start_from_preamble(const struct fsk *s, const struct fsk_row *row,
				struct fsk_start *start)
{
	int end = 1;

	while (end < row->n && row->bit[end] != row->bit[end - 1])
		end++;
	start->preamble = preamble_before(s, row->bit[0]) + end;
	if (start->preamble < PREAMBLE_KNOWN || row->good - end < 24)
		return false;
	if (!looks_like_data(row, end))
		return false;

	/*
	 * Default for an unknown sync word: the preamble is assumed to end with
	 * a 0. The data starts at the first 11, or at the second bit of the
	 * first 00.
	 */
	start->bit = row->bit[end] ? end - 1 : end;
	find_sync_word(row, end, start);
	return start->name || start->preamble >= PREAMBLE_ALONE;
}

/*
 * Bytes
 */

static void bits_to_bytes(const uint8_t *bit, int n, bool flip, uint8_t *out,
			  int max)
{
	int i;

	if (n > max * 8)
		n = max * 8;
	memset(out, 0, max);
	for (i = 0; i < n; i++)
		out[i / 8] |= (bit[i] ^ flip) << (7 - i % 8);
}

/* CRC-16 of the TI CC11xx: polynomial 0x8005, initial value 0xffff. */
static uint16_t crc16(const uint8_t *b, int n)
{
	unsigned int crc = 0xffff;
	int i;

	while (n--) {
		crc ^= *b++ << 8;
		for (i = 0; i < 8; i++)
			crc = crc & 0x8000 ? crc << 1 ^ 0x8005 : crc << 1;
	}
	return crc;
}

/*
 * PN9 whitening of the TI CC11xx: x^9 + x^5 + 1. The operation is its own
 * inverse.
 */
static void pn9(uint8_t *b, int n)
{
	unsigned int r = 0x1ff;
	int i;

	while (n--) {
		*b++ ^= r & 0xff;
		for (i = 0; i < 8; i++)
			r = r >> 1 | ((r ^ r >> 5) & 1) << 8;
	}
}

/**
 * unpack() - parse the CC11xx packet format: length, data, CRC-16
 * @raw: PACKET_BYTES bytes after the sync word
 * @bits: number of bits received after the sync word
 * @scrambled: remove the PN9 whitening first
 * @p: receives the length byte and the data if the CRC is valid
 *
 * Return: size of the packet including length and CRC, bytes. 0: other format.
 */
static int unpack(const uint8_t *raw, int bits, bool scrambled,
		  struct packet_entry *p)
{
	uint8_t b[PACKET_BYTES];
	int len;

	memcpy(b, raw, sizeof(b));
	if (scrambled)
		pn9(b, sizeof(b));
	len = b[0];
	if (len < 1 || len + 3 > PACKET_BYTES || (len + 3) * 8 > bits)
		return 0;
	if (crc16(b, len + 1) != (b[len + 1] << 8 | b[len + 2]))
		return 0;

	p->crc = CRC_RIGHT;
	p->bits = (len + 1) * 8;
	memcpy(p->data, b, sizeof(b));
	return len + 3;
}

/* Clear the buffer after the last valid bit. */
static void clear_rest(struct packet_entry *p)
{
	const int bytes = (p->bits + 7) / 8;

	if (p->bits % 8)
		p->data[p->bits / 8] &= 0xff00 >> p->bits % 8;
	memset(p->data + bytes, 0, PACKET_BYTES - bytes);
}

/**
 * fsk_read() - decode and log the pending packet
 * @s: the receiver
 * @khz: frequency that corresponds to 0 Hz in @s, kHz
 * @dial: tuned frequency, kHz
 * @when: start of the packet, seconds since 1970
 *
 * Return: index of the first sample after the packet, or -1 if it is invalid.
 */
static int fsk_read(const struct fsk *s, double khz, double dial, double when)
{
	static struct fsk_row row;
	struct packet_entry p = {
		.at = when,
		.khz = khz + s->found.mid / 1e3,
		.baud = lrint(FS / s->found.clock),
		.dev = lrint(s->found.dev),
		.crc = CRC_UNKNOWN,
		.kind = "FSK",
	};
	struct fsk_start start = { 0 };
	uint8_t raw[PACKET_BYTES];
	bool ok, scrambled = true;
	int used, bytes = 0;

	fsk_slice(s, &row);
	if (s->found.sync)
		ok = start_from_sync(&row, &start);
	else
		ok = start_from_preamble(s, &row, &start);
	if (!ok)
		return -1;

	bits_to_bytes(row.bit + start.bit, row.n - start.bit, start.flip, raw,
		      sizeof(raw));
	memcpy(p.data, raw, sizeof(raw));
	p.preamble = start.preamble;
	p.bits = row.good - start.bit;
	if (p.bits > PACKET_BYTES * 8)
		p.bits = PACKET_BYTES * 8;
	used = start.bit + p.bits;

	if (start.name) {
		bytes = unpack(raw, row.n - start.bit, true, &p);
		if (!bytes) {
			scrambled = false;
			bytes = unpack(raw, row.n - start.bit, false, &p);
		}
	}
	if (bytes) {
		used = start.bit + bytes * 8;
		snprintf(p.info, sizeof(p.info),
			 "sync %s, %d bytes%s, CRC valid", start.name,
			 p.data[0], scrambled ? ", PN9 whitening removed" : "");
	} else if (start.name) {
		snprintf(p.info, sizeof(p.info), "sync %s, undecoded bits",
			 start.name);
	} else {
		snprintf(p.info, sizeof(p.info), "unknown sync word, undecoded bits");
	}

	/* POCSAG at the tuned frequency is handled by pocsag.c. */
	if (start.name == pager_name) {
		if (fabs(p.khz - dial) < PAGER_NEAR)
			return (int)(s->found.t + used * s->found.clock);
		snprintf(p.info, sizeof(p.info),
			 "POCSAG, tune to this frequency to decode");
	}
	if (p.bits < 16)
		return -1;
	if (p.bits < PACKET_BYTES * 8)
		clear_rest(&p);
	packet_log_add(&p);
	return (int)(s->found.t + used * s->found.clock);
}

/*
 * Search
 */

/**
 * is_pure_tone() - check a power spectrum for a preamble
 * @power: power per bin
 * @n: size of the FFT
 *
 * Return: index of the strongest bin if it and its odd harmonics contain at
 * least 75 % of the power, otherwise 0.
 */
static int is_pure_tone(const float *power, int n)
{
	float top = 0, all = 0, in = 0;
	int i, h, k = 0;

	for (i = 1; i < n / 2; i++) {
		if (power[i] > top) {
			top = power[i];
			k = i;
		}
	}
	if (k < 5 || k > n * .27f)
		return 0;

	/* Bins far above the tone contain only noise and are ignored. */
	for (i = 1; i < n / 2 && i < fmax(100, 10 * k); i++)
		all += power[i];
	for (i = k - 1; i <= k + 1; i++)
		in += power[i];
	/* Square bits of low baud rates have odd harmonics. */
	for (h = 3; h <= 7; h += 2) {
		for (i = h * k - 3; i <= h * k + 3 && i < n / 2; i++) {
			if (i > k + 1)
				in += power[i];
		}
	}
	if (in < .75f * all || power[k] < .25f * all)
		return 0;
	return k;
}

/* Interpolate the frequency of a tone between bins, for a Hann window. */
static double between_lines(const float complex *x, int k)
{
	const float below = cabsf(x[k - 1]);
	const float above = cabsf(x[k + 1]);
	const float ratio = fmaxf(below, above) / cabsf(x[k]);
	const float off = (2 * ratio - 1) / (1 + ratio);

	return k + (above > below ? off : -off);
}

/* Round to a standard baud rate if the deviation is below 1 %. */
static double usual_clock(double clock)
{
	static const int usual[] = { 512,  600,	  1200,	 2400, 4800,
				     9600, 19200, 38400, 50000 };
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(usual); i++) {
		if (fabs(clock * usual[i] / FS - 1) < .01)
			clock = (double)FS / usual[i];
	}
	return clock;
}

/**
 * try_window() - search one window for a preamble
 * @s: the receiver, @s->found receives the result
 * @from: first sample
 * @n: size of the window, samples
 */
static void try_window(struct fsk *s, int from, int n)
{
	static float complex x[FSK_WINDOW_MAX];
	static float power[FSK_WINDOW_MAX / 2];
	const float *freq = s->freq + from;
	const double center = from + n / 2.;
	double tone, clock, dev, w;
	double weights = 0, mid = 0;
	double complex sum = 0;
	float mean = 0;
	int i, k;

	for (i = 0; i < n; i++)
		mean += freq[i] / n;
	for (i = 0; i < n; i++)
		x[i] = (freq[i] - mean) *
		       (.5f - .5f * cosf(2 * (float)M_PI * i / n));
	fft(x, n);
	for (i = 1; i < n / 2; i++)
		power[i] = crealf(x[i] * conjf(x[i]));
	k = is_pure_tone(power, n);
	if (!k)
		return;

	/* A preamble is a tone at half the baud rate. */
	tone = between_lines(x, k) / n;
	clock = usual_clock(.5 / tone);

	/* Amplitude and phase of the tone at the interpolated frequency. */
	for (i = 0; i < n; i++) {
		w = .5 - .5 * cos(2 * M_PI * i / n);
		sum += w * (freq[i] - mean) *
		       cexp(-2 * I * M_PI * tone * (from + i - center));
		weights += w;
		mid += w * freq[i];
	}
	dev = 2 * cabs(sum) / weights;

	/*
	 * The minimum tone spacing is half the baud rate (MSK), a deviation of
	 * 0.25 times the baud rate. The limit is lower to leave a margin.
	 */
	if (dev < 300 || dev < .18 * FS / clock)
		return;

	s->found = (struct fsk_found){
		.on = true,
		.t = center - carg(sum) / (2 * M_PI * tone),
		.clock = clock,
		.mid = mid / weights,
		.dev = dev,
	};
}

static void search_preamble(struct fsk *s)
{
	/* Low baud rates require long windows, short packets short ones. */
	static const int size[FSK_WINDOWS] = { 64, 256, 1024, FSK_WINDOW_MAX };
	int w;

	for (w = 0; w < FSK_WINDOWS; w++) {
		while (!s->found.on && s->next[w] + size[w] <= s->n) {
			if (s->next[w] >= s->from)
				try_window(s, s->next[w], size[w]);
			s->next[w] += size[w] / 4;
		}
	}
}

/**
 * struct pattern - reference waveform of preamble and sync word
 * @v: one value per sample, smoothed to approximate the filter
 * @mean: mean of @v
 */
struct pattern {
	float v[PATTERN];
	float mean;
};

/* Bit of the pattern: 16 preamble bits, then the sync word. */
static bool pattern_bit(int bit)
{
	if (bit < 16)
		return !(bit & 1);
	return SYNC_WORD >> (PATTERN_BITS - 1 - bit) & 1;
}

static void pattern_init(struct pattern *pattern)
{
	const double clock = FS / SYNC_BAUD;
	int i, j, bit;

	for (i = 0; i < PATTERN; i++) {
		for (j = -2; j <= 2; j++) {
			bit = (int)clamp(floor((i + .5 + j * .4) / clock), 0,
					 PATTERN_BITS - 1);
			pattern->v[i] += pattern_bit(bit) ? .2f : -.2f;
		}
		pattern->mean += pattern->v[i] / PATTERN;
	}
}

/**
 * struct match - correlation of the frequency signal with the pattern
 * @quality: correlation coefficient, 1: identical, 0: uncorrelated
 * @sum: sum of the frequency values, Hz
 * @scale: Hz per unit of the pattern
 */
struct match {
	float quality;
	double sum;
	double scale;
};

static struct match compare(const struct pattern *pattern, const float *freq)
{
	float y = 0, yy = 0, xy = 0, pp = 0;
	struct match m;
	float p, var;
	int i;

	for (i = 0; i < PATTERN; i++) {
		p = pattern->v[i] - pattern->mean;
		y += freq[i];
		yy += freq[i] * freq[i];
		xy += freq[i] * p;
		pp += p * p;
	}
	var = yy - y * y / PATTERN;
	m.quality = var > 1 ? xy / sqrtf(var * pp) : 0;
	m.sum = y;
	m.scale = (double)xy / pp;
	return m;
}

static void search_sync_word(struct fsk *s)
{
	static struct pattern pattern;
	const double clock = FS / SYNC_BAUD;
	struct match a, b, c;
	double shift;

	if (!pattern.v[0])
		pattern_init(&pattern);

	for (; s->corr + PATTERN + 2 <= s->n; s->corr++) {
		a = compare(&pattern, s->freq + s->corr);
		if (a.quality < .45f)
			continue; /* the common case */
		b = compare(&pattern, s->freq + s->corr + 1);
		c = compare(&pattern, s->freq + s->corr + 2);
		if (b.quality <= .55f || b.quality < a.quality ||
		    b.quality <= c.quality)
			continue;

		/* Parabolic interpolation of the peak between samples. */
		shift = .5 * (a.quality - c.quality) /
			(a.quality - 2 * b.quality + c.quality);
		s->found = (struct fsk_found){
			.on = true,
			.sync = true,
			.t = s->corr + 1 + shift + 16.5 * clock - .5,
			.clock = clock,
			.mid = b.sum / PATTERN - b.scale * pattern.mean,
			.dev = b.scale,
		};
		s->corr += PATTERN;
		return;
	}
}

/*
 * Input
 */

/* Discard the older half of the full buffer. */
static void drop_old_half(struct fsk *s)
{
	const int cut = FSK_KEEP / 2;
	int w;

	s->n -= cut;
	memmove(s->freq, s->freq + cut, s->n * sizeof(*s->freq));
	s->from = s->from > cut ? s->from - cut : 0;
	s->corr = s->corr > cut ? s->corr - cut : 0;
	for (w = 0; w < FSK_WINDOWS; w++)
		s->next[w] = s->next[w] > cut ? s->next[w] - cut : 0;
	s->found.t -= cut;
	if (s->found.t < 0)
		s->found.on = false;
}

/* Check whether the maximum length of the packet has been received. */
static bool packet_complete(const struct fsk *s)
{
	const struct fsk_found *f = &s->found;
	const int bits = f->clock < 8 ? FSK_BITS : FSK_BITS_SLOW;

	return f->on && s->n >= f->t + bits * f->clock + 4;
}

/* Process the pending packet and continue after it. @khz: 0 Hz in @s. */
static void take_packet(struct fsk *s, double khz, double dial)
{
	const double ago = (s->n - s->found.t) / FS;
	const int start = (int)s->found.t;
	struct timeval now;
	int w, end;

	gettimeofday(&now, NULL);
	end = fsk_read(s, khz, dial, now.tv_sec + now.tv_usec / 1e6 - ago);
	if (end > 0)
		s->from = end;
	else
		s->from = start + (int)(s->found.clock * 6);
	s->found.on = false;

	for (w = 0; w < FSK_WINDOWS; w++) {
		if (s->next[w] < s->from)
			s->next[w] = s->from;
	}
	if (end > 0 && s->corr < s->from)
		s->corr = s->from;
}

static void fsk_feed_one(struct fsk *s, const int16_t iq[][2], int n,
			 double middle, double dial)
{
	float complex y;
	int i;

	if (s->n + n > FSK_KEEP)
		drop_old_half(s);

	for (i = 0; i < n; i++) {
		y = iq[i][0] + I * iq[i][1];
		s->freq[s->n++] = channel_sample(&s->channel, y, dial - middle);
	}

	/* A sync word match takes precedence over a preamble. */
	if (!s->found.on || !s->found.sync) {
		search_preamble(s);
		if (!s->channel.half)
			search_sync_word(s);
	}
	if (packet_complete(s))
		take_packet(s, s->channel.half ? dial : middle, dial);
}

/**
 * fsk_feed() - process samples in both receivers
 * @iq: samples at 100 kS/s
 * @n: number of samples
 * @middle: center frequency of @iq, kHz
 * @dial: tuned frequency, kHz
 */
void fsk_feed(const int16_t iq[][2], int n, double middle, double dial)
{
	fsk_feed_one(&fsk_wide, iq, n, middle, dial);
	fsk_feed_one(&fsk_narrow, iq, n, middle, dial);
}

/*
 * Self-test: synthetic packets in noise must be decoded, noise and unmodulated
 * carriers must not yield packets.
 */

#define TEST_MAX 400000 /* samples */
#define TEST_BLOCK 120 /* samples per USB frame of the board */
#define TEST_TEXT "Hello, packet 0123456789"

enum { TEST_CHIP, TEST_2DD4, TEST_PAGER, TEST_UNKNOWN };

/**
 * struct test_signal - parameters of a synthetic packet
 * @name: label for the output
 * @baud: baud rate
 * @dev: deviation from the center to one tone, Hz
 * @mid: center between the tones, Hz
 * @kind: TEST_...
 * @skip: bytes before the text in the logged data
 */
struct test_signal {
	const char *name;
	double baud;
	double dev;
	double mid;
	int kind;
	int skip;
};

/* Approximately Gaussian, standard deviation 1, reproducible sequence. */
static double test_noise(void)
{
	static unsigned int r = 1;
	double sum = 0;
	int i;

	for (i = 0; i < 6; i++) {
		r = r * 1664525u + 1013904223u;
		sum += (r >> 8) / 16777216. - .5;
	}
	return sum * 1.414;
}

/**
 * test_send() - modulate bytes as FSK
 * @iq: resulting samples, TEST_MAX at most
 * @b: the bytes
 * @bytes: number of bytes, 0: noise only
 * @sig: signal parameters
 * @noise: standard deviation of I and Q. The signal amplitude is 100
 * @gap: samples of noise before and after the packet
 *
 * Return: number of samples.
 */
static int test_send(int16_t (*iq)[2], const uint8_t *b, int bytes,
		     const struct test_signal *sig, float noise, int gap)
{
	const int len = gap * 2 + (int)(bytes * 8 * FS / sig->baud);
	double phase = 0, re, im;
	int i, bit;
	bool one;

	for (i = 0; i < len && i < TEST_MAX; i++) {
		bit = i < gap ? -1 : (int)((i - gap) * sig->baud / FS);
		re = 0;
		im = 0;
		if (bit >= 0 && bit < bytes * 8) {
			one = b[bit / 8] >> (7 - bit % 8) & 1;
			phase += 2 * M_PI *
				 (sig->mid + (one ? sig->dev : -sig->dev)) / FS;
			re = 100 * cos(phase);
			im = 100 * sin(phase);
		}
		iq[i][0] = lrint(re + test_noise() * noise);
		iq[i][1] = lrint(im + test_noise() * noise);
	}
	return len < TEST_MAX ? len : TEST_MAX;
}

/* Build a packet of the given kind. Return: its size in bytes. */
static int test_packet(uint8_t *b, int kind)
{
	static const struct {
		int preamble;
		int bytes;
		uint8_t word[4];
	} sync[] = {
		[TEST_CHIP] = { 6, 4, { 0xd3, 0x91, 0xd3, 0x91 } },
		[TEST_2DD4] = { 6, 2, { 0x2d, 0xd4 } },
		[TEST_PAGER] = { 24, 4, { 0x7c, 0xd2, 0x15, 0xd8 } },
		[TEST_UNKNOWN] = { 6, 2, { 0xc3, 0x5a } },
	};
	const int len = strlen(TEST_TEXT);
	int n = sync[kind].preamble;
	uint16_t crc;
	int head;

	memset(b, 0xaa, n);
	memcpy(b + n, sync[kind].word, sync[kind].bytes);
	n += sync[kind].bytes;
	head = n;

	if (kind == TEST_CHIP)
		b[n++] = len;
	memcpy(b + n, TEST_TEXT, len);
	n += len;
	if (kind == TEST_CHIP) {
		crc = crc16(b + head, len + 1);
		b[n++] = crc >> 8;
		b[n++] = crc;
		pn9(b + head, n - head);
	}
	return n;
}

/* @narrow: also feed the narrow receiver, for signals within its bandwidth. */
static void test_feed(const int16_t iq[][2], bool narrow)
{
	fsk_feed_one(&fsk_wide, iq, TEST_BLOCK, 0, 0);
	if (narrow)
		fsk_feed_one(&fsk_narrow, iq, TEST_BLOCK, 0, 0);
}

static bool test_one(int16_t (*iq)[2], const struct test_signal *sig)
{
	static const int16_t quiet[TEST_BLOCK][2];
	const bool narrow = fabs(sig->mid) + sig->dev < 6000;
	const struct packet_entry *p;
	uint8_t b[80] = { 0 };
	unsigned int k;
	int i, n;
	bool ok;

	fsk_reset();
	packet_log.n = 0;
	n = test_send(iq, b, test_packet(b, sig->kind), sig, 25, 8000);
	for (i = 0; i + TEST_BLOCK <= n; i += TEST_BLOCK)
		test_feed(iq + i, narrow);
	for (i = 0; i < 1200; i++)
		test_feed(quiet, narrow);

	/* Both receivers can log the same packet. */
	ok = packet_log.n >= 1 && packet_log.n <= 2;
	for (k = 0; k < packet_log.n && k < PACKETS; k++) {
		p = &packet_log.list[k];
		ok &= !memcmp(p->data + sig->skip, TEST_TEXT,
			      strlen(TEST_TEXT));
		ok &= sig->kind != TEST_CHIP || p->crc == CRC_RIGHT;
	}
	printf("%s packets %-22s %s\n", ok ? "ok  " : "FAIL", sig->name,
	       packet_log.n ? packet_log.list[0].info : "no packet");
	return ok;
}

/*
 * 6 blocks of 4 s without a packet: 3 of noise, 2 with one carrier, 1 with two.
 */
static bool test_nothing(int16_t (*iq)[2])
{
	static const struct test_signal none = { .baud = 1000 };
	int k, i, n;
	double a, second;

	fsk_reset();
	packet_log.n = 0;
	for (k = 0; k < 6; k++) {
		n = test_send(iq, NULL, 0, &none, 100, TEST_MAX / 2);
		second = k == 4 ? 100 : 0;
		for (i = 0; k > 2 && i < n; i++) {
			a = 2 * M_PI * i / FS;
			iq[i][0] += lrint(300 * cos(a * 7000) +
					  second * cos(a * 9500));
			iq[i][1] += lrint(300 * sin(a * 7000) +
					  second * sin(a * 9500));
		}
		for (i = 0; i + TEST_BLOCK <= n; i += TEST_BLOCK)
			test_feed(iq + i, true);
	}
	printf("%s false packets in 24 s of noise and carriers: %u\n",
	       packet_log.n ? "FAIL" : "ok  ", packet_log.n);
	return !packet_log.n;
}

/* Return: number of failed tests. */
int fsk_test(void)
{
	static const struct test_signal signals[] = {
		{ "38450 baud, scrambled", 38450, 19000, 3000, TEST_CHIP, 1 },
		{ "9600 baud, 2DD4", 9600, 10000, -9000, TEST_2DD4, 0 },
		{ "1200 baud, pager", 1200, 4500, 8000, TEST_PAGER, 0 },
		{ "4800 baud, unknown", 4800, 3000, 0, TEST_UNKNOWN, 2 },
	};
	int16_t (*iq)[2] = calloc(TEST_MAX, sizeof(*iq));
	unsigned int i;
	int bad = 0;

	if (!iq)
		return 1;
	for (i = 0; i < ARRAY_SIZE(signals); i++)
		bad += !test_one(iq, &signals[i]);
	bad += !test_nothing(iq);

	fsk_reset();
	packet_log.n = 0;
	free(iq);
	return bad;
}
