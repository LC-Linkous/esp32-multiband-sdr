// SPDX-License-Identifier: GPL-3.0-only
/*
 * Self-test of the DMR decoder with synthetic direct mode and repeater signals.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "demod.h"
#include "dmr.h"
#include "dmr_data.h"
#include "dmr_fec.h"
#include "packets.h"
#include "util.h"

#define CLOCK (FS / 4800.)
#define BLOCK 120 /* samples per USB frame */
#define SLOT 144 /* symbols: 30 ms */
#define BURST 132
#define CACH 12
#define RAMP 6 /* symbols, 1.25 ms, the maximum of the standard */
#define SLOTS 80 /* capacity of the transmit buffer: 2.4 s */
#define SYMBOLS (SLOTS * SLOT)
#define TAIL (FS * 3 / 2) /* samples without signal, exceeds the slot timeout */

#define FROM 1234567
#define TO 2407
#define COLOR 5

#define REPEATER_DATA 0xdff57d75df5d
#define RADIO_DATA 0xd5d7f77fd757
#define VOICE_FLIP 0xaaaaaaaaaaaa

/**
 * struct tx - transmit buffer
 * @symbol: -3 to 3
 * @on: transmitter is on
 * @repeater: bursts have a CACH and base station sync words
 */
static struct {
	int8_t symbol[SYMBOLS];
	bool on[SYMBOLS];
	bool repeater;
} tx;

static void put_symbols(int at, const uint8_t *bit, int symbols)
{
	int i, v;

	for (i = 0; i < symbols; i++) {
		v = bit[2 * i + 1] ? 3 : 1;
		tx.symbol[at + i] = bit[2 * i] ? -v : v;
		tx.on[at + i] = true;
	}
}

/* @slot: index in units of 30 ms. @bit: 264 bits of the burst. */
static void put_burst(int slot, const uint8_t *bit)
{
	const int number = slot & 1;
	uint8_t cach[2 * CACH] = { 0 };

	put_symbols(slot * SLOT + CACH, bit, BURST);
	if (!tx.repeater)
		return;
	cach[0] = 1;
	cach[4] = number;
	cach[14] = 1 ^ number;
	cach[18] = number;
	cach[22] = 1 ^ number;
	put_symbols(slot * SLOT, cach, CACH);
}

/* Data burst. @info: 196 encoded bits. */
static void put_info(int slot, int type, const uint8_t *info)
{
	const uint32_t word = dmr_slot_type_word(COLOR, type);
	const uint64_t sync = tx.repeater ? REPEATER_DATA : RADIO_DATA;
	uint8_t bit[2 * BURST];

	memcpy(bit, info, 98);
	bits_put(bit + 98, word >> 10, 10);
	bits_put(bit + 108, sync >> 24, 24);
	bits_put(bit + 132, sync & 0xffffff, 24);
	bits_put(bit + 156, word & 0x3ff, 10);
	memcpy(bit + 166, info + 98, 98);
	put_burst(slot, bit);
}

static void put_block(int slot, int type, const uint8_t *bytes)
{
	uint8_t info[DMR_INFO];

	if (type == DMR_RATE_34)
		dmr_trellis_encode(bytes, info);
	else
		dmr_bptc_encode(bytes, info);
	put_info(slot, type, info);
}

/* Data header, CSBK or other block with a CRC-CCITT. */
static void put_checked(int slot, int type, uint8_t *bytes, uint16_t mask)
{
	const uint16_t crc = dmr_crc16(bytes, 10) ^ mask;

	bytes[10] = crc >> 8;
	bytes[11] = crc;
	put_block(slot, type, bytes);
}

/* Voice LC header or terminator. */
static void put_lc(int slot, int type, const uint8_t *lc, uint8_t mask)
{
	uint8_t b[12];
	int i;

	memcpy(b, lc, 9);
	dmr_lc_parity(lc, b + 9);
	for (i = 9; i < 12; i++)
		b[i] ^= mask;
	put_block(slot, type, b);
}

/* Voice superframe with random voice bits and @lc as embedded LC. */
static void put_voice(int slot, const uint8_t *lc)
{
	static const int marks[] = { 0, 1, 3, 3, 2, 0 };
	const uint64_t sync = (tx.repeater ? REPEATER_DATA : RADIO_DATA) ^
			      VOICE_FLIP;
	uint8_t raw[128], bit[2 * BURST];
	uint32_t word;
	int n, i;

	dmr_embedded_lc_encode(lc, raw);
	for (n = 0; n < 6; n++) {
		for (i = 0; i < 2 * BURST; i++)
			bit[i] = rand() >> 8 & 1;
		if (!n) {
			bits_put(bit + 108, sync >> 24, 24);
			bits_put(bit + 132, sync & 0xffffff, 24);
		} else {
			word = dmr_emb_word(COLOR, marks[n]);
			bits_put(bit + 108, word >> 8, 8);
			bits_put(bit + 148, word & 0xff, 8);
			if (n < 5)
				memcpy(bit + 116, raw + 32 * (n - 1), 32);
		}
		put_burst(slot + 2 * n, bit);
	}
}

/**
 * put_data() - queue a data packet
 * @slot: index of the first burst
 * @type: DMR_RATE_12 or DMR_RATE_34
 * @confirmed: blocks have a serial number and a CRC-9
 * @data: payload
 * @n: length of @data, bytes
 */
static void put_data(int slot, int type, bool confirmed, const uint8_t *data,
		     int n)
{
	const int size = type == DMR_RATE_12 ? 12 : 18;
	const int used = confirmed ? size - 2 : size;
	const int blocks = (n + 4 + used - 1) / used;
	const int total = blocks * used;
	const int pad = total - 4 - n;
	const int mask = type == DMR_RATE_12 ? 0x0f0 : 0x1ff;
	uint8_t all[600] = { 0 }, b[18];
	uint8_t head[12] = {
		0x80 | (pad & 16) | (confirmed ? 3 : 2),
		4 << 4 | (pad & 15),
		TO >> 16,
		TO >> 8 & 0xff,
		TO & 0xff,
		FROM >> 16,
		FROM >> 8 & 0xff,
		FROM & 0xff,
		0x80 | blocks,
	};
	uint32_t crc;
	int i;

	memcpy(all, data, n);
	crc = dmr_crc32(all, total - 4);
	for (i = 0; i < 4; i++)
		all[total - 4 + i] = crc >> 8 * i;

	put_checked(slot, DMR_DATA_HEADER, head, 0xcccc);
	for (i = 0; i < blocks; i++) {
		if (confirmed) {
			b[0] = i << 1;
			b[1] = 0;
			memcpy(b + 2, all + i * used, used);
			crc = dmr_crc9(b, size) ^ mask;
			b[0] |= crc >> 8;
			b[1] = crc;
		} else {
			memcpy(b, all + i * used, used);
		}
		put_block(slot + 2 + 2 * i, type, b);
	}
}

/* Build an IPv4/UDP packet. Return: its length in bytes. */
static int make_udp(uint8_t *out, int port, const uint8_t *data, int n)
{
	memset(out, 0, 28);
	out[0] = 0x45;
	out[3] = 28 + n;
	out[9] = 17;
	out[20] = port >> 8;
	out[21] = port;
	out[22] = port >> 8;
	out[23] = port;
	out[25] = 8 + n;
	memcpy(out + 28, data, n);
	return 28 + n;
}

/*
 * Text message in the AnyTone format: UTF-16, little endian. @first: character
 * before @text, 0: none.
 */
static void put_message(int slot, const char *text, unsigned int first)
{
	uint8_t data[300] = { 0, 0x4a, 0xe0, 0, 0x91, 4, 0x0d, 0, 0x0a, 0 };
	uint8_t packet[400];
	int n = 10;

	if (first) {
		data[n++] = first & 255;
		data[n++] = first >> 8;
	}
	for (; *text; text++) {
		data[n++] = *text;
		data[n++] = 0;
	}
	put_data(slot, DMR_RATE_12, false, packet,
		 make_udp(packet, 5016, data, n));
}

/*
 * Modulator and channel
 */

static double noise(double amount)
{
	double v = 0;
	int i;

	for (i = 0; i < 6; i++)
		v += rand() / (double)RAND_MAX - .5;
	return v * 1.414 * amount;
}

/* Frequency deviation in Hz at the time @t in symbols. */
static double deviation(double t)
{
	const int first = (int)t - 4;
	double sum = 0;
	int i;

	for (i = first; i <= first + 9; i++) {
		if (i >= 0 && i < SYMBOLS)
			sum += tx.symbol[i] * dmr_pulse(t - i);
	}
	return sum * 648;
}

/* Amplitude at the time @t in symbols, ramps are outside of the bursts. */
static double power(double t)
{
	const int k = lrint(t);
	int d;

	for (d = 0; d < RAMP; d++) {
		if ((k >= d && k - d < SYMBOLS && tx.on[k - d]) ||
		    (k + d < SYMBOLS && tx.on[k + d]))
			return 100. * (RAMP - d) / RAMP;
	}
	return 0;
}

/* @amount: RMS noise per I/Q component, the signal amplitude is 100. */
static void transmit(double amount)
{
	int16_t iq[BLOCK][2];
	double phase = 0, t, a;
	int i, n = 0;

	dmr_reset();
	packet_log.n = 0;
	for (i = 0; i < SYMBOLS * CLOCK + TAIL; i++) {
		t = i / CLOCK;
		a = power(t);
		/* Carrier offset of 300 Hz. */
		phase += 2 * M_PI * (deviation(t) + 300) / FS;
		iq[n][0] = lrint(a * cos(phase) + noise(amount));
		iq[n][1] = lrint(a * sin(phase) + noise(amount));
		if (++n == BLOCK) {
			dmr_feed(iq, BLOCK, 0, 0);
			n = 0;
		}
	}
	memset(&tx, 0, sizeof(tx));
}

/* Find an entry with valid CRC that contains both strings. */
static const struct packet_entry *logged(const char *text, const char *info)
{
	unsigned int i;

	for (i = 0; i < packet_log.n && i < PACKETS; i++) {
		if (strstr(packet_log.list[i].text, text) &&
		    strstr(packet_log.list[i].info, info) &&
		    packet_log.list[i].crc == CRC_RIGHT)
			return &packet_log.list[i];
	}
	return NULL;
}

static bool near(const struct packet_entry *p, double lat, double lon)
{
	return p && p->has_place && fabs(p->lat - lat) < .0002 &&
	       fabs(p->lon - lon) < .0002;
}

static bool report(bool ok, const char *what)
{
	unsigned int i;

	printf("%s DMR: %s\n", ok ? "ok  " : "FAIL", what);
	for (i = 0; !ok && i < packet_log.n; i++)
		printf("       %s | %s\n", packet_log.list[i].info,
		       packet_log.list[i].text);
	return ok;
}

/*
 * Test cases
 */

static const uint8_t call_lc[9] = {
	0,
	0,
	0,
	TO >> 16,
	TO >> 8 & 0xff,
	TO & 0xff,
	FROM >> 16,
	FROM >> 8 & 0xff,
	FROM & 0xff,
};

/* Late entry: call without LC header, with talker alias and position. */
static bool test_call(void)
{
	/* "Radio 1, Test" with 8 bits per character */
	static const uint8_t alias1[9] = {
		4, 0, 1 << 6 | 13 << 1, 'R', 'a', 'd', 'i', 'o', ' ',
	};
	static const uint8_t alias2[9] = {
		5, 0, '1', ',', ' ', 'T', 'e', 's', 't',
	};
	const uint32_t lat = 59.3 / 180 * (1 << 24);
	const uint32_t lon = 18.1 / 360 * (1 << 25);
	uint8_t gps[9] = { 8 };
	bool ok;
	int i;

	for (i = 0; i < 4; i++)
		gps[2 + i] = lon >> (24 - 8 * i);
	for (i = 0; i < 3; i++)
		gps[6 + i] = lat >> (16 - 8 * i);

	put_voice(0, call_lc);
	put_voice(12, alias1);
	put_voice(24, alias2);
	put_voice(36, gps);
	put_lc(48, DMR_TERMINATOR, call_lc, 0x99);
	transmit(20);
	ok = logged("Voice call start", "color code 5, call 1234567 to group 2407") &&
	     logged("Radio 1, Test", "call 1234567") &&
	     logged("Voice call end", "1234567") &&
	     near(logged("", "position"), 59.3, 18.1);
	return report(ok, "call with name and position");
}

/* The low byte of the first character is below 32, like a line break. */
static bool test_first(void)
{
	put_message(0, "au tam", 0x10d);
	transmit(20);
	return report(logged("\u010dau tam", "text message"),
		      "text message, first letter not ASCII");
}

/* @amount: noise, see transmit(). */
static bool test_message(double amount, const char *what)
{
	put_message(0, "Hello from \"DMR\"! 73", 0);
	transmit(amount);
	return report(logged("Hello from \"DMR\"! 73",
			     "data 1234567 to group 2407, text message"),
		      what);
}

/* Content defined by a manufacturer must not be read as standard content. */
static bool test_manufacturer(void)
{
	uint8_t gps[9] = { 8, 16, 1, 2, 3, 4, 5, 6, 7 };
	uint8_t own[12] = { 0xbe, 16, 0, 0, 1, 2, 3, 4, 5, 6 };
	uint8_t standard[12] = { 0xb8, 0, 0, 0, 0, 0, 7, 0, 0, 9 };
	bool ok;

	put_voice(0, call_lc);
	put_voice(12, gps);
	put_checked(24, DMR_CSBK, own, 0xa5a5);
	put_checked(26, DMR_CSBK, standard, 0xa5a5);
	transmit(20);
	ok = logged("Voice call start", "") && !logged("", "position") &&
	     logged("", "control message 62 of manufacturer 16") &&
	     logged("", "control message 56, 9 to 7");
	return report(ok, "messages of a manufacturer");
}

/* A position that is not a number must not reach the packet log. */
static bool test_no_number(void)
{
	static const char rmc[] = "$GPRMC,1,A,nan,N,nan,E";
	const struct packet_entry *p;

	put_data(0, DMR_RATE_34, true, (const uint8_t *)rmc, strlen(rmc));
	transmit(20);
	p = logged("$GPRMC,1,A,nan", "");
	return report(p && !p->has_place, "position that is not a number");
}

/* NMEA sentence in confirmed data at rate 3/4. */
static bool test_gps(void)
{
	static const char rmc[] =
		"$GPRMC,120000,A,5920.5000,N,01803.2500,E,010.0,090.0,291226,,*00\r\n";

	put_data(0, DMR_RATE_34, true, (const uint8_t *)rmc, strlen(rmc));
	transmit(20);
	return report(near(logged("$GPRMC", "19 km/h"), 59.341667, 18.054167),
		      "NMEA position, rate 3/4, confirmed");
}

/* Binary NMEA position in one UDT block. */
static bool test_nmea_bits(void)
{
	uint8_t head[12] = {
		0,	   5,	       TO >> 16,	 TO >> 8 & 0xff,
		TO & 0xff, FROM >> 16, FROM >> 8 & 0xff, FROM & 0xff,
	};
	uint8_t bit[96] = { 0, 1, 0, 1 }, b[12];
	int i;

	bits_put(bit + 4, 10, 7);
	bits_put(bit + 11, 59, 7);
	bits_put(bit + 18, 20, 6);
	bits_put(bit + 24, 5000, 14);
	bits_put(bit + 38, 18, 8);
	bits_put(bit + 46, 3, 6);
	bits_put(bit + 52, 2500, 14);
	for (i = 0; i < 12; i++)
		b[i] = bits_get(bit + 8 * i, 8);
	put_checked(0, DMR_DATA_HEADER, head, 0xcccc);
	put_checked(2, DMR_RATE_12, b, 0);
	transmit(20);
	return report(near(logged("", "position, 19 km/h"), 59.341667,
			   -18.054167),
		      "binary NMEA position");
}

/* Short location report in single block data and in a UDP packet. */
static bool test_lip(void)
{
	const uint32_t lat = 59.3 / 180 * (1 << 24);
	const uint32_t lon = -18.1 / 360 * (1 << 25) + (1 << 25);
	uint8_t bit[96] = { 0 }, b[12], packet[60];
	int i, at;
	bool ok;

	for (at = 6; at >= 4; at -= 2) {
		memset(bit, 0, sizeof(bit));
		bits_put(bit + at, lon, 25);
		bits_put(bit + at + 25, lat, 24);
		bits_put(bit + at + 52, 20, 7);
		bits_put(bit + at + 59, 4, 4);
		for (i = 0; i < 12; i++)
			b[i] = bits_get(bit + 8 * i, 8);
		if (at == 6)
			put_checked(0, DMR_SINGLE_BLOCK, b, 0x3333);
		else
			put_data(4, DMR_RATE_12, false, packet,
				 make_udp(packet, 5017, b, 10));
	}
	transmit(20);
	ok = packet_log.n == 2 &&
	     near(logged("", "color code 5, position, 20 km/h, 90"), 59.3, -18.1) &&
	     near(logged("", "location, position, 20 km/h"), 59.3, -18.1);
	return report(ok, "short location reports");
}

/* Repeater with a voice call in slot 1 and data in slot 2. */
static bool test_repeater(void)
{
	int i;
	bool ok;

	tx.repeater = true;
	put_lc(2, DMR_LC_HEADER, call_lc, 0x96);
	for (i = 0; i < 4; i++)
		put_voice(4 + 12 * i, call_lc);
	put_lc(52, DMR_TERMINATOR, call_lc, 0x99);
	put_message(7, "in the other slot", 0);
	transmit(20);
	ok = logged("Voice call start", "slot 1, call") &&
	     logged("in the other slot", "slot 2, data");
	return report(ok && packet_log.n == 3, "repeater, both slots occupied");
}

static bool test_silence(void)
{
	int16_t iq[BLOCK][2];
	int i, k;

	dmr_reset();
	packet_log.n = 0;
	for (i = 0; i < 30 * FS / BLOCK; i++) {
		for (k = 0; k < BLOCK; k++) {
			iq[k][0] = lrint(noise(100));
			iq[k][1] = lrint(noise(100));
		}
		dmr_feed(iq, BLOCK, 0, 0);
	}
	return report(!packet_log.n, "no packets in 30 s of noise");
}

/* Return: number of failed tests. */
int dmr_test(void)
{
	int bad = 0;

	bad += !test_call();
	bad += !test_message(20, "text message");
	bad += !test_message(70, "text message, weak signal");
	bad += !test_gps();
	bad += !test_no_number();
	bad += !test_first();
	bad += !test_manufacturer();
	bad += !test_nmea_bits();
	bad += !test_lip();
	bad += !test_repeater();
	bad += !test_silence();
	dmr_reset();
	packet_log.n = 0;
	return bad;
}
