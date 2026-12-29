// SPDX-License-Identifier: GPL-3.0-only
/*
 * IEEE 802.11 frame reception.
 *
 * At 2.4 GHz the board transfers the frames of its hardware decoder.
 *
 * At 5 GHz the hardware decoder is not usable: reception through 11/6 of the
 * PLL frequency yields an inverted spectrum. The board transfers raw captures
 * of 0.2 ms instead, which are decoded here (IEEE 802.11, clause 17).
 *
 * Data frames with 80 MHz bandwidth exceed the capture bandwidth. Control
 * frames are sent as non-HT duplicates, with a copy on each 20 MHz channel.
 * Three of these are within the capture and are combined to improve the SNR.
 * Of HT and VHT frames only the PHY header is decoded: bandwidth, streams, MCS.
 * Of HE frames only the duration is determined.
 */
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demod.h"
#include "firmware/main/nets.h"
#include "remote_id.h"
#include "util.h"
#include "wifi.h"

#define CHANNELS 3 /* 20 MHz channels per capture */
#define DECIMATE 4 /* 80 to 20 MS/s */
#define LEN (WIFI_PIECE / DECIMATE)
#define TAPS 65

#define FFT 64
#define GUARD 16
#define SYMBOL (FFT + GUARD) /* samples */
#define EDGE 26 /* subcarriers -26 to 26 */
#define CARRIERS (2 * EDGE + 1)
#define DATA 48
#define PILOTS 4

#define WINDOW 96 /* autocorrelation window in the L-STF, samples */
#define SYMBOLS (LEN / SYMBOL + 1)
#define BITS_MAX (SYMBOLS * 216)
#define SIGNAL_BITS 24
#define TINY .000001f /* prevents division by zero */

/**
 * struct rate - non-HT OFDM rate
 * @code: RATE field of the L-SIG, R1 is the most significant bit
 * @mbit: data rate, Mbit/s
 * @bits: coded bits per subcarrier
 * @data_bits: data bits per symbol
 * @holes: length of @kept
 * @kept: puncturing pattern, 1: the coded bit is transmitted
 */
struct rate {
	int code;
	int mbit;
	int bits;
	int data_bits;
	int holes;
	const char *kept;
};

static const struct rate rates[] = {
	{ 13, 6, 1, 24, 1, "1" },     { 15, 9, 1, 36, 6, "111001" },
	{ 5, 12, 2, 48, 1, "1" },     { 7, 18, 2, 72, 6, "111001" },
	{ 9, 24, 4, 96, 1, "1" },     { 11, 36, 4, 144, 6, "111001" },
	{ 1, 48, 6, 192, 4, "1110" }, { 3, 54, 6, 216, 6, "111001" },
};

/**
 * struct signal - detected frame
 * @y: samples of each channel, starting up to 20 samples before the detected
 *     position, corrected for the carrier frequency offset
 * @n: samples per channel
 * @at: start of the first long training symbol, 3 samples early
 * @h: channel estimate per subcarrier, smoothed
 * @noise: noise power per subcarrier in each channel
 * @weight: sum of the SNR of all channels, for each data subcarrier
 * @snr: SNR of all channels combined, dB
 * @best: channel with the highest SNR
 */
struct signal {
	float complex y[CHANNELS][LEN];
	int n;
	int at;
	float complex h[CHANNELS][CARRIERS];
	float noise[CHANNELS];
	float weight[DATA];
	double snr;
	int best;
};

/* L-LTF, subcarriers -26 to 26. */
static const char training[] =
	"++--++-+-++++++--++-+-++++0+--++-+-+-----++--+-+-++++";

static const int pilots[PILOTS] = { -21, -7, 7, 21 };

static float complex turn[FFT]; /* exp(j * 2 * pi * i / 64) */
static float complex long_symbol[FFT];
static int data_carrier[DATA];
static float pilot_sign[127];
static uint8_t code[128]; /* coded bits for state and input bit */

static float train_sign(int k)
{
	const char c = training[k + EDGE];

	return c == '+' ? 1 : c == '-' ? -1 : 0;
}

static int parity(int v)
{
	return __builtin_popcount(v) & 1;
}

/* Scrambler, x^7 + x^4 + 1. @state: 7 bits. Return: the next bit. */
static int scramble(int *state)
{
	const int bit = (*state >> 6 ^ *state >> 3) & 1;

	*state = (*state << 1 | bit) & 127;
	return bit;
}

static void prepare(void)
{
	int i, k, state = 127;

	if (code[1])
		return;
	for (i = 0; i < FFT; i++)
		turn[i] = cexpf(2 * (float)M_PI * I * i / FFT);
	for (i = 0; i < FFT; i++) {
		long_symbol[i] = 0;
		for (k = -EDGE; k <= EDGE; k++)
			long_symbol[i] +=
				train_sign(k) * turn[(k * i % FFT + FFT) % FFT];
	}
	for (i = 0, k = -EDGE; k <= EDGE; k++) {
		if (k && abs(k) != 7 && abs(k) != 21)
			data_carrier[i++] = k;
	}
	for (i = 0; i < 127; i++)
		pilot_sign[i] = scramble(&state) ? -1 : 1;
	for (i = 0; i < 128; i++)
		code[i] = parity(i & 0133) << 1 | parity(i & 0171);
}

/* DFT of 64 samples, subcarriers -26 to 26. */
static void carriers(const float complex *x, float complex *out)
{
	float complex sum;
	int i, k;

	for (k = -EDGE; k <= EDGE; k++) {
		sum = 0;
		for (i = 0; i < FFT; i++)
			sum += x[i] * turn[-k * i & (FFT - 1)];
		out[k + EDGE] = sum;
	}
}

/*
 * Channelization
 */

static int compare_floats(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;

	return (x > y) - (x < y);
}

/* Normalize a channel to a median power of 1, to equalize the noise levels. */
static void normalize(float complex *y)
{
	static float power[LEN];
	float scale;
	int i;

	for (i = 0; i < LEN; i++)
		power[i] = crealf(y[i] * conjf(y[i]));
	qsort(power, LEN, sizeof(*power), compare_floats);
	scale = 1 / sqrtf(power[LEN / 2] + TINY);
	for (i = 0; i < LEN; i++)
		y[i] *= scale;
}

/*
 * Mix, low-pass filter and decimate one channel to 20 MS/s. @off: offset from
 * the center of @x, MHz.
 */
static void take_channel(const float complex *x, double off, float complex *y)
{
	static float complex moved[WIFI_PIECE + TAPS];
	static float h[TAPS];
	const int half = TAPS / 2;
	float complex sum;
	double t, all = 0;
	int i, k;

	if (!h[half]) {
		for (i = 0; i < TAPS; i++) {
			t = (i - half) * 19. / 80;
			h[i] = (t ? sin(M_PI * t) / (M_PI * t) : 1) *
			       kaiser((double)(i - half) / (half + 1));
			all += h[i];
		}
		for (i = 0; i < TAPS; i++)
			h[i] /= all;
	}
	for (i = 0; i < WIFI_PIECE; i++) {
		t = fmod(off / 80 * i, 1);
		moved[half + i] = x[i] * (float complex)cexp(-2 * M_PI * I * t);
	}
	for (i = 0; i < LEN; i++) {
		sum = 0;
		for (k = 0; k < TAPS; k++)
			sum += h[k] * moved[i * DECIMATE + k];
		y[i] = sum;
	}
	normalize(y);
}

/*
 * Frame detection and synchronization
 */

/*
 * Normalized autocorrelation of the L-STF, which has a period of 16 samples,
 * summed over all channels. @fit: 0 to 1 per position.
 */
static void compare_starts(const float complex y[][LEN], float *fit,
			   float complex *product)
{
	static float energy[LEN];
	float complex p = 0;
	float e = 0;
	int c, i;

	for (i = 0; i < LEN; i++) {
		for (c = 0; c < CHANNELS; c++) {
			e += crealf(y[c][i] * conjf(y[c][i]));
			if (i >= WINDOW)
				e -= crealf(y[c][i - WINDOW] *
					    conjf(y[c][i - WINDOW]));
		}
		if (i >= WINDOW - 1)
			energy[i - WINDOW + 1] = e;
	}
	for (i = 0; i + 16 < LEN; i++) {
		for (c = 0; c < CHANNELS; c++) {
			p += y[c][i + 16] * conjf(y[c][i]);
			if (i >= WINDOW)
				p -= y[c][i + 16 - WINDOW] *
				     conjf(y[c][i - WINDOW]);
		}
		if (i >= WINDOW - 1)
			product[i - WINDOW + 1] = p;
	}
	for (i = 0; i < LEN - 16 - WINDOW; i++)
		fit[i] = cabsf(product[i]) /
			 sqrtf(fmaxf(energy[i] * energy[i + 16], TINY));
}

/* Frequency shift all channels by -@step radians per sample. */
static void correct_frequency(struct signal *s, double step)
{
	float complex w;
	int c, i;

	for (i = 0; i < s->n; i++) {
		w = cexp(-I * step * i);
		for (c = 0; c < CHANNELS; c++)
			s->y[c][i] *= w;
	}
}

/*
 * Locate the two long training symbols and correct the residual frequency
 * offset. Return: false if there are none.
 */
static bool find_long(struct signal *s)
{
	const int from = 60, places = 360 - FFT + 1;
	float fit[360], best = 0;
	float complex sum, phase = 0;
	int c, i, k;

	memset(fit, 0, sizeof(fit));
	for (c = 0; c < CHANNELS; c++) {
		for (i = 0; i < places; i++) {
			sum = 0;
			for (k = 0; k < FFT; k++)
				sum += s->y[c][from + i + k] *
				       conjf(long_symbol[k]);
			fit[i] += crealf(sum * conjf(sum));
		}
	}
	for (i = 0; i + FFT < places; i++) {
		if (fit[i] + fit[i + FFT] > best) {
			best = fit[i] + fit[i + FFT];
			s->at = from + i;
		}
	}
	if (!best)
		return false;
	for (c = 0; c < CHANNELS; c++) {
		for (i = s->at; i < s->at + FFT; i++)
			phase += s->y[c][i + FFT] * conjf(s->y[c][i]);
	}
	correct_frequency(s, cargf(phase) / FFT);
	/* Margin within the guard interval. */
	s->at -= 3;
	return true;
}

/*
 * Average the channel estimate over five subcarriers. The linear phase slope
 * due to the timing offset is removed first and restored afterwards.
 */
static void smooth(const float complex *h, float complex *out)
{
	float complex flat[CARRIERS], sum = 0;
	float slope;
	int i, k, m;

	for (i = 1; i < CARRIERS; i++)
		sum += h[i] * conjf(h[i - 1]);
	slope = cargf(sum);
	for (i = 0; i < CARRIERS; i++)
		flat[i] = h[i] * cexpf(-I * slope * (i - EDGE));
	/* The DC subcarrier is not used, interpolate it. */
	flat[EDGE] = (flat[EDGE - 1] + flat[EDGE + 1]) / 2;
	for (i = 0; i < CARRIERS; i++) {
		sum = 0;
		for (k = -2; k <= 2; k++) {
			m = i + k;
			if (m < 0)
				m = 0;
			if (m >= CARRIERS)
				m = CARRIERS - 1;
			sum += flat[m];
		}
		out[i] = sum / 5 * cexpf(I * slope * (i - EDGE));
	}
}

/*
 * Estimate channel and noise from the long training symbols. Return: false if
 * the two symbols do not correlate.
 */
static bool learn_channels(struct signal *s)
{
	float complex a[CARRIERS], b[CARRIERS], h[CARRIERS], both = 0;
	float pa = 0, pb = 0, power, noise, snr, best = 0, all = 0;
	int c, i;

	memset(s->weight, 0, sizeof(s->weight));
	for (c = 0; c < CHANNELS; c++) {
		carriers(s->y[c] + s->at, a);
		carriers(s->y[c] + s->at + FFT, b);
		power = 0;
		noise = 0;
		for (i = 0; i < CARRIERS; i++) {
			both += a[i] * conjf(b[i]);
			pa += crealf(a[i] * conjf(a[i]));
			pb += crealf(b[i] * conjf(b[i]));
			h[i] = (a[i] + b[i]) / 2 * train_sign(i - EDGE);
			power += crealf(h[i] * conjf(h[i])) / (CARRIERS - 1);
			noise += crealf((a[i] - b[i]) * conjf(a[i] - b[i])) /
				 (2 * CARRIERS);
		}
		s->noise[c] = noise + TINY;
		smooth(h, s->h[c]);
		snr = fmaxf(power / s->noise[c] - .5f, 0);
		all += snr;
		if (snr > best) {
			best = snr;
			s->best = c;
		}
		for (i = 0; i < DATA; i++) {
			h[0] = s->h[c][data_carrier[i] + EDGE];
			s->weight[i] +=
				crealf(h[0] * conjf(h[0])) / s->noise[c];
		}
	}
	s->snr = 10 * log10(fmaxf(all, .01f));
	return cabsf(both) > .45f * sqrtf(pa * pb);
}

/*
 * Symbol demodulation and FEC
 */

/*
 * Equalize and combine one symbol, symbol 0 is the L-SIG. Return: false if it
 * is beyond the end of the capture.
 */
static bool read_symbol(const struct signal *s, int number, float complex *z)
{
	const int at = s->at + 2 * FFT + SYMBOL * number + GUARD;
	float complex got[CARRIERS], sum[CARRIERS], low, high, w;
	float slope;
	int c, i, k;

	if (at + FFT > s->n)
		return false;
	memset(sum, 0, sizeof(sum));
	for (c = 0; c < CHANNELS; c++) {
		carriers(s->y[c] + at, got);
		for (i = 0; i < CARRIERS; i++)
			sum[i] += got[i] * conjf(s->h[c][i]) / s->noise[c];
	}

	/* Estimate common phase error and phase slope from the pilots. */
	low = sum[pilots[0] + EDGE] + sum[pilots[1] + EDGE];
	high = sum[pilots[2] + EDGE] - sum[pilots[3] + EDGE];
	w = conjf(low + high) * pilot_sign[number % 127];
	w /= fmaxf(cabsf(w), TINY);
	slope = cargf(high * conjf(low)) / 28 / 2;
	for (i = 0; i < DATA; i++) {
		k = data_carrier[i];
		z[i] = sum[k + EDGE] * w * cexpf(-I * slope * k) /
		       fmaxf(s->weight[i], TINY);
	}
	return true;
}

/* Soft decisions for one axis of the constellation. Positive: 0. */
static void soft_axis(float v, int bits, float weight, float *out)
{
	out[0] = -v * weight;
	if (bits > 1)
		out[1] = (fabsf(v) - (bits == 2 ? 2 : 4)) * weight;
	if (bits > 2)
		out[2] = (fabsf(fabsf(v) - 4) - 2) * weight;
}

/* Demap and deinterleave the soft bits of a symbol. */
static void soft_bits(const struct signal *s, const float complex *z, int bits,
		      float *out)
{
	const int n = DATA * bits, group = bits > 1 ? bits / 2 : 1;
	const float scale = sqrtf(bits == 1 ? 1 :
				  bits == 2 ? 2 :
				  bits == 4 ? 10 :
					      42);
	float mixed[DATA * 6];
	int i, k;

	for (i = 0; i < DATA; i++) {
		soft_axis(crealf(z[i]) * scale, group, s->weight[i],
			  mixed + i * bits);
		if (bits > 1)
			soft_axis(cimagf(z[i]) * scale, group, s->weight[i],
				  mixed + i * bits + group);
	}
	for (k = 0; k < n; k++) {
		i = n / 16 * (k % 16) + k / 16;
		out[k] = mixed[group * (i / group) +
			       (i + n - 16 * i / n) % group];
	}
}

/**
 * viterbi() - decode the convolutional code, K = 7, 133 and 171 octal
 * @soft: two soft bits per data bit, positive: 0, punctured: 0.0
 * @n: number of data bits
 * @ended: the data ends with six tail bits
 * @out: decoded bits
 */
static void viterbi(const float *soft, int n, bool ended, uint8_t *out)
{
	static uint64_t from[BITS_MAX];
	float now[64], next[64], best, v[4], m[2];
	int i, k, t, s, pick;

	for (s = 0; s < 64; s++)
		now[s] = s ? -1e9f : 0;
	for (i = 0; i < n; i++) {
		for (k = 0; k < 4; k++)
			v[k] = (k & 2 ? -soft[2 * i] : soft[2 * i]) +
			       (k & 1 ? -soft[2 * i + 1] : soft[2 * i + 1]);
		from[i] = 0;
		best = -1e30f;
		for (t = 0; t < 64; t++) {
			/* Two predecessors, they differ in the oldest bit. */
			for (k = 0; k < 2; k++) {
				s = (t << 1 & 63) | k;
				m[k] = now[s] + v[code[(t & 32) << 1 | s]];
			}
			pick = m[1] > m[0];
			next[t] = m[pick];
			from[i] |= (uint64_t)pick << t;
			best = fmaxf(best, next[t]);
		}
		for (t = 0; t < 64; t++)
			now[t] = next[t] - best;
	}
	for (s = 0, t = 1; t < 64 && !ended; t++) {
		if (now[t] > now[s])
			s = t;
	}
	for (i = n - 1; i >= 0; i--) {
		out[i] = s >> 5;
		s = (s << 1 & 63) | (from[i] >> s & 1);
	}
}

/* Integer from @n bits starting at @at, least significant bit first. */
static int number(const uint8_t *bit, int at, int n)
{
	int i, v = 0;

	for (i = 0; i < n; i++)
		v |= bit[at + i] << i;
	return v;
}

/*
 * Frame parsing
 */

/* Check CRC-8 and tail bits of an HT-SIG or VHT-SIG-A. */
static bool header_right(const uint8_t *bit)
{
	int i, c = 255;

	for (i = 0; i < 34; i++)
		c = ((c << 1) ^ (((c >> 7) ^ bit[i]) & 1 ? 7 : 0)) & 255;
	for (i = 0; i < 8; i++) {
		if (((~c >> (7 - i)) & 1) != bit[34 + i])
			return false;
	}
	return !number(bit, 42, 6);
}

/*
 * Decode the two symbols of an HT-SIG or VHT-SIG-A. @a, @b: the first, second
 * symbol is QBPSK, rotated by 90 degrees.
 */
static bool read_header(const struct signal *s, bool a, bool b, uint8_t *bit)
{
	float complex z[DATA];
	float soft[4 * SIGNAL_BITS];
	int i, k;

	for (i = 0; i < 2; i++) {
		if (!read_symbol(s, 1 + i, z))
			return false;
		for (k = 0; k < DATA; k++)
			z[k] *= (i ? b : a) ? -I : 1;
		soft_bits(s, z, 1, soft + i * DATA);
	}
	viterbi(soft, 2 * SIGNAL_BITS, true, bit);
	return header_right(bit);
}

/**
 * read_fast() - decode the PHY header of an HT, VHT or HE frame
 * @s: the signal
 * @length: LENGTH field of the L-SIG, indicates only the duration
 * @head: bits of the L-SIG
 * @p: receives header and description
 *
 * Return: false if the frame has none of these formats.
 */
static bool read_fast(const struct signal *s, int length, const uint8_t *head,
		      struct packet_entry *p)
{
	static const int widths[] = { 20, 40, 80, 160 };
	const double ms = ((length + 5) / 3 * 4 + 20) / 1e3;
	uint8_t bit[2 * SIGNAL_BITS], again[SIGNAL_BITS], bytes[6] = { 0 };
	float complex z[DATA];
	float soft[2 * SIGNAL_BITS];
	char text[120];
	int i, group;

	if (length % 3) {
		/* HE frames repeat the L-SIG (RL-SIG). */
		if (!read_symbol(s, 1, z))
			return false;
		soft_bits(s, z, 1, soft);
		viterbi(soft, SIGNAL_BITS, true, again);
		if (memcmp(again, head, SIGNAL_BITS))
			return false;
		snprintf(text, sizeof(text), "Data, 802.11ax, %.2f ms", ms);
		packet_set_text(p, (uint8_t *)text, strlen(text));
		return true;
	}
	if (read_header(s, false, true, bit)) {
		group = number(bit, 4, 6);
		if (group && group != 63)
			snprintf(text, sizeof(text),
				 "Data, 802.11ac, %d MHz, multi-user, %.2f ms",
				 widths[number(bit, 0, 2)], ms);
		else
			snprintf(text, sizeof(text),
				 "Data, 802.11ac, %d MHz, %d SS, MCS %d, %.2f ms",
				 widths[number(bit, 0, 2)],
				 number(bit, 10, 3) + 1,
				 number(bit, 28, 4), ms);
	} else if (read_header(s, true, true, bit)) {
		snprintf(text, sizeof(text),
			 "Data, 802.11n, %d MHz, %d SS, MCS %d, %.2f ms",
			 bit[7] ? 40 : 20, number(bit, 0, 7) / 8 + 1,
			 number(bit, 0, 7) % 8, ms);
	} else {
		return false;
	}
	for (i = 0; i < 48; i++)
		bytes[i / 8] |= bit[i] << (7 - i % 8);
	packet_set_data(p, bytes, sizeof(bytes));
	packet_set_text(p, (uint8_t *)text, strlen(text));
	return true;
}

static const char *frame_name(int type, int subtype)
{
	static const char *const manage[16] = {
		[0] = "Association request",
		[1] = "Association response",
		[4] = "Probe request",
		[5] = "Probe response",
		[8] = "Beacon",
		[10] = "Disassociation",
		[11] = "Authentication",
		[12] = "Deauthentication",
		[13] = "Action",
	};
	static const char *const control[16] = {
		[2] = "Trigger",
		[4] = "Beamforming report poll",
		[5] = "NDP announcement",
		[8] = "Block ack request",
		[9] = "Block ack",
		[10] = "PS-Poll",
		[11] = "RTS",
		[12] = "CTS",
		[13] = "Ack",
		[14] = "CF-End",
	};
	const char *name = NULL;

	if (type == 0)
		name = manage[subtype];
	else if (type == 1)
		name = control[subtype];
	else if (type == 2)
		name = subtype & 4 ? "Null data" : "Data";
	return name ? name : "Other";
}

static void add_address(struct text *t, const char *word, const uint8_t *a)
{
	if (a[0] == 255 && a[5] == 255) {
		text_add(t, " %s broadcast", word);
		return;
	}
	text_add(t, " %s %02x:%02x:%02x:%02x:%02x:%02x", word, a[0], a[1], a[2],
		 a[3], a[4], a[5]);
}

/*
 * SSID element of a beacon or probe response, starting at the length byte. @n:
 * number of bytes received. Return: NULL if there is none.
 */
static const uint8_t *network_name(const uint8_t *d, int n)
{
	const int type = d[0] & 0xfc;

	if ((type != 0x80 && type != 0x50) || n < 38 || d[36] || d[37] > 32 ||
	    n < 38 + d[37])
		return NULL;
	return d + 37;
}

/* Describe a non-HT frame as text. */
static void describe(const uint8_t *d, int n, struct packet_entry *p)
{
	const int type = d[0] >> 2 & 3, subtype = d[0] >> 4;
	const uint8_t *name = network_name(d, n);
	uint8_t from[6];
	char buf[PACKET_TEXT];
	struct text t = { .buf = buf, .size = sizeof(buf) };

	text_add(&t, "%s", frame_name(type, subtype));
	/* A hidden SSID is empty or consists of zeros. */
	if (name && name[0] && name[1])
		text_add(&t, ", SSID %.*s", name[0], (const char *)name + 1);
	else if (name)
		text_add(&t, ", SSID hidden");
	if (n >= 16) {
		memcpy(from, d + 10, 6);
		/*
		 * Control frames: the I/G bit of the TA signals the bandwidth.
		 */
		if (type == 1)
			from[0] &= 0xfe;
		if (type != 1 || subtype != 12)
			add_address(&t, "from", from);
	}
	add_address(&t, "to", d + 4);
	packet_set_text(p, (uint8_t *)buf, t.len);
	/* Remote ID, if present, replaces the text. */
	remote_id_frame(d, n, p);
}

/* Check the FCS, included in @n, by the CRC-32 residue. */
static bool frame_right(const uint8_t *d, int n)
{
	uint32_t c = ~0u;
	int i, k;

	for (i = 0; i < n; i++) {
		c ^= d[i];
		for (k = 0; k < 8; k++)
			c = c >> 1 ^ (c & 1 ? 0xedb88320 : 0);
	}
	return c == 0xdebb20e3;
}

/*
 * Plausibility check for a truncated beacon. At 6 Mbit/s a beacon usually
 * exceeds the capture, and the FCS is missing.
 */
static bool beacon_start(const uint8_t *d, int n)
{
	static const uint8_t start[10] = { 0x80, 0,   0,   0,	255,
					   255,	 255, 255, 255, 255 };

	return n >= 38 && !memcmp(d, start, sizeof(start)) &&
	       !memcmp(d + 10, d + 16, 6) && network_name(d, n);
}

/*
 * Decode a non-HT frame. Return: false if the FCS is wrong, or if it is
 * truncated and not a beacon.
 */
static bool read_plain(const struct signal *s, const struct rate *r, int length,
		       struct packet_entry *p)
{
	static float soft[2 * BITS_MAX + 512];
	static uint8_t bit[BITS_MAX], d[BITS_MAX / 8 + 1];
	const int wanted = 16 + 8 * length + 6;
	const int per_symbol = r->bits * DATA;
	float complex z[DATA];
	float got[DATA * 6];
	int i, k, n = 0, bits, state;

	for (i = 0; i * r->data_bits < wanted; i++) {
		if (!read_symbol(s, 1 + i, z))
			break;
		soft_bits(s, z, r->bits, got);
		for (k = 0; k < per_symbol; n++)
			soft[n] = r->kept[n % r->holes] == '1' ? got[k++] : 0;
		/* Punctured bits at the end of the symbol. */
		while (n < 2 * (i + 1) * r->data_bits)
			soft[n++] = 0;
	}
	bits = n / 2 < wanted ? n / 2 : wanted;
	if (bits < 16 + 8 * 14)
		return false;
	viterbi(soft, bits, bits == wanted, bit);

	/* The first seven SERVICE bits are 0 and yield the scrambler state. */
	state = 0;
	for (i = 0; i < 7; i++)
		state = state << 1 | bit[i];
	if (!state)
		return false;
	for (i = 7; i < bits; i++)
		bit[i] ^= scramble(&state);
	n = bits == wanted ? length : (bits - 16) / 8 - 1;
	for (i = 0; i < n; i++)
		d[i] = number(bit, 16 + 8 * i, 8);

	if (bits == wanted && frame_right(d, n))
		p->crc = CRC_RIGHT;
	else if (beacon_start(d, n))
		p->crc = CRC_UNKNOWN;
	else
		return false;
	packet_set_data(p, d, n);
	describe(d, n, p);
	return true;
}

/* Decode the L-SIG at @s, then the frame. Return: false if it is invalid. */
static bool read_frame(const struct signal *s, int first_mhz,
		       struct packet_entry *p)
{
	const struct rate *r = NULL;
	float complex z[DATA];
	float soft[2 * SIGNAL_BITS];
	uint8_t bit[SIGNAL_BITS];
	int i, length, want = 0;

	if (!read_symbol(s, 0, z))
		return false;
	soft_bits(s, z, 1, soft);
	viterbi(soft, SIGNAL_BITS, true, bit);
	for (i = 0; i < 4; i++)
		want = want << 1 | bit[i];
	for (i = 0; i < (int)ARRAY_SIZE(rates); i++) {
		if (rates[i].code == want)
			r = &rates[i];
	}
	length = number(bit, 5, 12);
	if (!r || bit[4] || parity(number(bit, 0, 18)) || length < 14)
		return false;

	memset(p, 0, sizeof(*p));
	p->at = unix_time();
	p->khz = (first_mhz + 20 * s->best) * 1e3;
	p->baud = r->mbit * 1000000;
	p->crc = CRC_RIGHT;
	snprintf(p->kind, sizeof(p->kind), "Wi-Fi");
	snprintf(p->info, sizeof(p->info), "SNR %.0f dB", s->snr);
	p->snr = lrint(s->snr);
	/* HT, VHT and HE frames have an L-SIG with a rate of 6 Mbit/s. */
	if (r->mbit == 6 && read_fast(s, length, bit, p)) {
		p->baud = 0;
		return true;
	}
	return read_plain(s, r, length, p);
}

/*
 * Frames from the hardware decoder
 */

/* Data rate in bit/s, 0: unknown, for HT and later formats. */
static int chip_baud(int format, int rate)
{
	static const int slow[4] = { 1000000, 2000000, 5500000, 11000000 };
	int i, code = 0;

	if (!format)
		return slow[rate & 3];
	if (format > 1)
		return 0;
	/* RATE field of the L-SIG in reverse bit order. */
	for (i = 0; i < 4; i++)
		code |= (rate >> i & 1) << (3 - i);
	for (i = 0; i < (int)ARRAY_SIZE(rates); i++) {
		if (rates[i].code == code)
			return rates[i].mbit * 1000000;
	}
	return 0;
}

static const char *generation(int format)
{
	if (format < 2)
		return "";
	if (format == 2)
		return ", 802.11n";
	return format == 3 || format == 11 ? ", 802.11ac" : ", 802.11ax";
}

/**
 * wifi_packet() - process a packet from the board
 * @raw: struct packet, as received over USB
 * @heard: incremented by the frame count of each turn, which includes frames
 *         that were not transferred
 * @out: the decoded frame
 *
 * Return: false if the packet does not contain a frame.
 */
bool wifi_packet(const uint8_t *raw, unsigned int *heard,
		 struct packet_entry *out)
{
	struct packet p;
	int format, used;
	struct text t = { .buf = out->info, .size = sizeof(out->info) };

	memcpy(&p, raw, sizeof(p));
	if (p.kind == PACKET_TURN)
		*heard += p.more;
	if (p.kind != PACKET_FRAME || p.len < 10)
		return false;
	used = p.len < sizeof(p.data) ? p.len : sizeof(p.data);
	if ((p.data[0] & 0x0c) == 0x08 && used > PACKET_DATA_HEAD)
		used = PACKET_DATA_HEAD;

	memset(out, 0, sizeof(*out));
	describe(p.data, used, out);
	format = p.more >> 8 & 15;
	out->at = unix_time();
	out->khz = p.mhz * 1e3;
	out->baud = chip_baud(format, p.more & 31);
	out->crc = CRC_RIGHT;
	snprintf(out->kind, sizeof(out->kind), "Wi-Fi");
	text_add(&t, "%d dBm, %d bytes%s", p.rssi, p.len, generation(format));
	packet_set_data(out, p.data, used);
	return true;
}

/*
 * Interface
 */

/* Center of the 2.4 GHz channel closest to @khz, in MHz. 0: out of band. */
int wifi_channel_mhz(double khz)
{
	const int channel = lround((khz / 1e3 - 2407) / 5);

	if (khz < 2400e3 || khz > 2484e3)
		return 0;
	return 2407 + 5 * (int)clamp(channel, 1, 13);
}

/* Center of the lowest of the three channels captured for @khz, in MHz. */
int wifi_first_mhz(double khz)
{
	return khz > 5250e3 ? 5260 : 5180;
}

/* Receive frequency in kHz, midway between the first and second channel. */
long wifi_lo_khz(int first_mhz)
{
	return (first_mhz + 10) * 1000L;
}

/**
 * wifi_decode() - decode all frames in a raw capture
 * @raw: WIFI_PIECE samples at 80 MS/s, in the format of the board
 * @first_mhz: center of the first channel, MHz
 * @out: receives up to WIFI_FRAMES frames
 *
 * Return: number of frames.
 */
int wifi_decode(const uint32_t *raw, int first_mhz, struct packet_entry *out)
{
	static float complex x[WIFI_PIECE], y[CHANNELS][LEN], product[LEN];
	static float fit[LEN];
	static struct signal s;
	const int end = LEN - 16 - WINDOW;
	float complex mean = 0;
	int c, i, k, best, from, at = 0, n = 0;

	prepare();
	for (i = 0; i < WIFI_PIECE; i++) {
		x[i] = ((int32_t)(raw[i] << 22) >> 22) +
		       I * ((int32_t)(raw[i] << 12) >> 22);
		mean += x[i] / WIFI_PIECE;
	}
	for (i = 0; i < WIFI_PIECE; i++)
		x[i] -= mean;
	for (c = 0; c < CHANNELS; c++)
		take_channel(x, 20 * c - 10, y[c]);
	compare_starts(y, fit, product);

	while (at < end && n < WIFI_FRAMES) {
		if (fit[at] < .4f) {
			at += 4;
			continue;
		}
		for (best = at, k = at; k < at + 80 && k < end; k++) {
			if (fit[k] > fit[best])
				best = k;
		}
		at = best + 120;
		from = best > 20 ? best - 20 : 0;
		s.n = LEN - from;
		if (s.n < 700)
			break;
		for (c = 0; c < CHANNELS; c++)
			memcpy(s.y[c], y[c] + from, s.n * sizeof(**y));
		correct_frequency(&s, cargf(product[best]) / 16);
		if (find_long(&s) && learn_channels(&s) &&
		    read_frame(&s, first_mhz, out + n)) {
			n++;
			at = best + 400;
		}
	}
	return n;
}
