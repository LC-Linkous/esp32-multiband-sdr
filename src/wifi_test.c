// SPDX-License-Identifier: GPL-3.0-only
/*
 * Self-test of the 802.11 receiver with synthetic frames.
 */
#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "firmware/main/nets.h"
#include "util.h"
#include "wifi.h"

#define SAMPLES (WIFI_PIECE / 4) /* at 20 MS/s */

static float complex air[SAMPLES];
static int filled;

/* L-STF and L-LTF, subcarriers -26 to 26. */
static const char short_start[] =
	"00+000-000+000-000-000+0000000-000-000+000+000+000+00";
static const char long_start[] =
	"++--++-+-++++++--++-+-++++0+--++-+-+-----++--+-+-++++";

/*
 * Append @n samples of an OFDM signal. @first: sample index within the symbol,
 * negative: cyclic prefix.
 */
static void add_carriers(const float complex *carrier, int first, int n)
{
	int i, k;

	for (i = 0; i < n && filled < SAMPLES; i++, filled++) {
		for (k = -26; k <= 26; k++)
			air[filled] += carrier[k + 26] * cexp(2 * M_PI * I * k *
							      (first + i) / 64);
	}
}

static void add_start(const char *signs, float complex unit, int first, int n)
{
	float complex carrier[53];
	int i;

	for (i = 0; i < 53; i++)
		carrier[i] = signs[i] == '+' ? unit :
			     signs[i] == '-' ? -unit :
					       0;
	add_carriers(carrier, first, n);
}

/* Convolutional code, rate 1/2. */
static void encode(const uint8_t *bit, int n, uint8_t *out)
{
	int i, state = 0;

	for (i = 0; i < n; i++) {
		state = (state >> 1) | bit[i] << 6;
		out[2 * i] = __builtin_popcount(state & 0133) & 1;
		out[2 * i + 1] = __builtin_popcount(state & 0171) & 1;
	}
}

/*
 * Append one symbol. @bits: per subcarrier, 1 or 4. @unit: 1: BPSK, I: QBPSK.
 */
static void add_symbol(const uint8_t *coded, int bits, int number,
		       float complex unit)
{
	static const float level[4] = { -3, 3, -1, 1 };
	float complex carrier[53] = { 0 };
	uint8_t mixed[192];
	const int n = 48 * bits, group = bits > 1 ? bits / 2 : 1;
	int i, j, k, state = 127, sign = 0;

	for (k = 0; k < n; k++) {
		i = n / 16 * (k % 16) + k / 16;
		j = group * (i / group) + (i + n - 16 * i / n) % group;
		mixed[j] = coded[k];
	}
	for (i = 0; i <= number; i++) {
		sign = (state >> 6 ^ state >> 3) & 1;
		state = (state << 1 | sign) & 127;
	}
	for (i = 0, k = -26; k <= 26; k++) {
		if (!k)
			continue;
		if (k == -21 || k == -7 || k == 7 || k == 21) {
			carrier[k + 26] = (k == 21) != sign ? -1 : 1;
			continue;
		}
		if (bits == 1)
			carrier[k + 26] = mixed[i] ? unit : -unit;
		else
			carrier[k + 26] =
				(level[mixed[4 * i] + 2 * mixed[4 * i + 1]] +
				 I * level[mixed[4 * i + 2] +
					   2 * mixed[4 * i + 3]]) /
				sqrtf(10);
		i++;
	}
	add_carriers(carrier, -16, 80);
}

/* Append L-STF, L-LTF and L-SIG. */
static void add_header(int code, int length)
{
	uint8_t bit[24] = { 0 }, coded[48];
	int i, sum = 0;

	add_start(short_start, (1 + I) * sqrtf(13 / 6.f), 0, 160);
	add_start(long_start, 1, -32, 160);
	for (i = 0; i < 4; i++)
		bit[i] = code >> (3 - i) & 1;
	for (i = 0; i < 12; i++)
		bit[5 + i] = length >> i & 1;
	for (i = 0; i < 17; i++)
		sum += bit[i];
	bit[17] = sum & 1;
	encode(bit, 24, coded);
	add_symbol(coded, 1, 0, 1);
}

/* Append a non-HT frame. @fast: 24 Mbit/s, otherwise 6 Mbit/s. */
static void add_frame(const uint8_t *d, int n, bool fast)
{
	static uint8_t bit[8192], coded[2 * 8192];
	const int per_symbol = fast ? 96 : 24;
	const int total = 16 + 8 * n + 6;
	const int symbols = (total + per_symbol - 1) / per_symbol;
	int i, b, state = 93;

	memset(bit, 0, sizeof(bit));
	for (i = 0; i < 8 * n; i++)
		bit[16 + i] = d[i / 8] >> i % 8 & 1;
	for (i = 0; i < symbols * per_symbol; i++) {
		b = (state >> 6 ^ state >> 3) & 1;
		state = (state << 1 | b) & 127;
		bit[i] ^= b;
	}
	memset(bit + total - 6, 0, 6);
	add_header(fast ? 9 : 13, n);
	encode(bit, symbols * per_symbol, coded);
	for (i = 0; i < symbols; i++)
		add_symbol(coded + 2 * i * per_symbol, fast ? 4 : 1, 1 + i, 1);
}

/* Append the header of a VHT frame: 80 MHz, 2 streams, MCS 7. */
static void add_fast(void)
{
	uint8_t bit[48] = { 0 }, coded[96];
	int i, c = 255;

	bit[1] = 1;
	bit[2] = 1;
	bit[10] = 1;
	bit[28] = 1;
	bit[29] = 1;
	bit[30] = 1;
	for (i = 0; i < 34; i++)
		c = ((c << 1) ^ ((c >> 7 ^ bit[i]) & 1 ? 7 : 0)) & 255;
	for (i = 0; i < 8; i++)
		bit[34 + i] = ~c >> (7 - i) & 1;
	add_header(13, 300);
	encode(bit, 48, coded);
	add_symbol(coded, 1, 1, 1);
	add_symbol(coded + 48, 1, 2, I);
}

static void add_check(uint8_t *d, int n)
{
	uint32_t c = ~0u;
	int i, k;

	for (i = 0; i < n; i++) {
		c ^= d[i];
		for (k = 0; k < 8; k++)
			c = c >> 1 ^ (c & 1 ? 0xedb88320 : 0);
	}
	for (i = 0; i < 4; i++)
		d[n + i] = ~c >> 8 * i;
}

/* Approximately Gaussian, standard deviation 1, reproducible sequence. */
static float noise(void)
{
	static uint32_t state = 1;
	float sum = 0;
	int i;

	for (i = 0; i < 12; i++) {
		state = state * 1664525 + 1013904223;
		sum += state / 4294967296.f - .5f;
	}
	return sum;
}

/*
 * Generate a raw capture with a copy on each channel and a frequency offset of
 * 30 kHz. @loud: amplitude factor, 0: noise only.
 */
static void record(uint32_t *raw, float loud)
{
	float complex v, sum;
	double t;
	int c, i, k;

	for (i = 0; i < WIFI_PIECE; i++) {
		/* Interpolate from 20 to 80 MS/s. */
		sum = 0;
		for (k = i / 4 - 8; k <= i / 4 + 8; k++) {
			t = i / 4. - k;
			if (k >= 0 && k < SAMPLES)
				sum += air[k] *
				       (float)(t ? sin(M_PI * t) / (M_PI * t) *
							       (.5 +
								.5 * cos(M_PI *
									 t /
									 9)) :
						   1);
		}
		v = 0;
		for (c = 0; c < 3; c++)
			v += sum *
			     cexp(2 * M_PI * I *
					  fmod((20 * c - 10 + .03) / 80 * i,
					       1) +
				  I * c);
		v = v * loud + 20 * (noise() + I * noise());
		raw[i] = ((int)lrintf(crealf(v)) & 1023) |
			 ((uint32_t)lrintf(cimagf(v)) & 1023) << 10;
	}
}

static void clear_air(void)
{
	memset(air, 0, sizeof(air));
	filled = 300;
}

static int check(const char *what, bool ok)
{
	printf("%s Wi-Fi: %s\n", ok ? "ok  " : "FAIL", what);
	return !ok;
}

/* Packets of the hardware decoder: a data frame, then the count of a turn. */
static int test_chip(void)
{
	struct packet p = {
		.magic = PACKET_MAGIC,
		.mhz = 2437,
		.len = 1500,
		.kind = PACKET_FRAME,
		.rssi = -51,
		.more = 9 | 1 << 8,
		.data = { 0x88, 0x42, 0, 0, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0,
			  2 },
	};
	const uint8_t *raw = (const uint8_t *)&p;
	struct packet_entry e;
	unsigned int heard = 0;
	bool ok;

	ok = wifi_packet(raw, &heard, &e) && e.baud == 24000000 &&
	     e.bits == 8 * PACKET_DATA_HEAD &&
	     !strcmp(e.info, "-51 dBm, 1500 bytes") &&
	     !strcmp(e.text,
		     "Data from 02:00:00:00:00:02 to 02:00:00:00:00:01");
	p.kind = PACKET_TURN;
	p.more = 7;
	ok = ok && !wifi_packet(raw, &heard, &e) && heard == 7;
	return check("frame of the hardware decoder", ok);
}

/* Return: number of failed tests. */
int wifi_test(void)
{
	static uint32_t raw[WIFI_PIECE];
	static struct packet_entry got[WIFI_FRAMES];
	uint8_t ack[32] = { 0x94, 0, 0, 0, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2 };
	uint8_t beacon[200] = { 0x80, 0, 0, 0, 255, 255, 255, 255, 255, 255, 2,
				0,    0, 0, 0, 3,   2,	 0,   0,   0,	0,   3 };
	int n, i, bad = 0;
	bool ok;

	clear_air();
	add_check(ack, 28);
	add_frame(ack, 32, true);
	filled += 300;
	add_fast();
	record(raw, 5);
	n = wifi_decode(raw, 5180, got);
	ok = n > 0 && got[0].crc == CRC_RIGHT && got[0].bits == 256 &&
	     !strcmp(got[0].text,
		     "Block ack from 02:00:00:00:00:02 to 02:00:00:00:00:01");
	bad += check("block ack at 24 Mbit/s", ok);
	bad += check("VHT PHY header",
		     n == 2 && strstr(got[1].text,
				      "802.11ac, 80 MHz, 2 SS, MCS 7"));

	clear_air();
	memcpy(beacon + 37, "\4Test", 5);
	add_check(beacon, 196);
	add_frame(beacon, 200, false);
	record(raw, 5);
	n = wifi_decode(raw, 5260, got);
	ok = n == 1 && got[0].crc == CRC_UNKNOWN &&
	     !strcmp(got[0].text,
		     "Beacon, SSID Test from 02:00:00:00:00:03 to broadcast");
	bad += check("truncated beacon", ok);

	bad += test_chip();

	clear_air();
	for (i = n = 0; i < 20; i++) {
		record(raw, 0);
		n += wifi_decode(raw, 5180, got);
	}
	return bad + check("no frames in noise", !n);
}
