// SPDX-License-Identifier: GPL-3.0-only
/*
 * APRS receiver: AX.25 UI frames, 1200 baud AFSK on an FM carrier.
 *
 * Tones of 1200 and 2200 Hz, NRZI: a tone change is a 0, no change is a 1.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aprs.h"
#include "channel.h"
#include "demod.h"
#include "packets.h"
#include "util.h"

#define BAUD 1200
#define BIT 83 /* samples per bit, rounded */
#define WAVE 500 /* samples, common period of both tones: 5 ms */
#define LOW_CYCLES 6 /* 1200 Hz, cycles in WAVE */
#define HIGH_CYCLES 11 /* 2200 Hz, cycles in WAVE */

#define FLAG 0x7e /* HDLC flag, delimits frames */
#define ADDRESS 7 /* bytes */
#define FRAME_MIN (2 * ADDRESS + 2 + 2)
#define FRAME_MAX 400
#define CRC_GOOD 0xf0b8 /* CRC residue of a frame with valid FCS */

/**
 * struct tone - sliding correlator for one tone
 * @part: samples of the last bit period, mixed to 0 Hz
 * @sum: sum of @part
 * @wave: cycles in WAVE samples
 */
struct tone {
	double complex part[BIT];
	double complex sum;
	int wave;
};

/**
 * struct aprs_rx - bit and frame synchronization
 * @gain: weight of the high tone. The level ratio of the tones depends on the
 *	transmitter, therefore several receivers operate in parallel
 * @high: current tone
 * @last: tone at the last bit
 * @clock: bit phase, 0 to 1, a bit is sampled at 1
 * @shift: last eight bits, the newest is the MSB
 * @ones: number of consecutive 1 bits
 * @on: a flag was received, frame in progress
 * @frame: received bytes
 * @bits: number of bits in @frame
 */
struct aprs_rx {
	float gain;
	bool high;
	bool last;
	float clock;
	uint8_t shift;
	int ones;
	bool on;
	uint8_t frame[FRAME_MAX];
	int bits;
};

static struct channel channel = { .half = 7500 };
static struct tone low_tone = { .wave = LOW_CYCLES };
static struct tone high_tone = { .wave = HIGH_CYCLES };
static struct aprs_rx receivers[] = {
	{ .gain = 1 },
	{ .gain = .55f },
	{ .gain = 1.8f },
};

static long now; /* sample counter */
static double khz; /* tuned frequency */

/* Last logged frame, used to drop duplicates from the other receivers. */
static uint16_t logged_crc;
static long logged_at = -FS;

/* Discard all state, required after retuning. */
void aprs_reset(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(receivers); i++)
		receivers[i] = (struct aprs_rx){ .gain = receivers[i].gain };
	logged_at = now - FS;
}

/*
 * Frames
 */

static uint16_t crc_step(uint16_t crc, uint8_t byte)
{
	int i;

	crc ^= byte;
	for (i = 0; i < 8; i++)
		crc = crc & 1 ? crc >> 1 ^ 0x8408 : crc >> 1;
	return crc;
}

static uint16_t crc_of(const uint8_t *data, int n)
{
	uint16_t crc = 0xffff;

	while (n--)
		crc = crc_step(crc, *data++);
	return crc;
}

/* Decode call sign and SSID, e.g. N0CALL-9. Return: false if invalid. */
static bool read_address(const uint8_t *a, char *out)
{
	int i, c, n = 0;

	for (i = 0; i < ADDRESS - 1; i++) {
		c = a[i] >> 1;
		if (c == ' ')
			continue;
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
			return false;
		out[n++] = c;
	}
	out[n] = 0;
	if (a[6] >> 1 & 15)
		snprintf(out + n, 4, "-%d", a[6] >> 1 & 15);
	return n > 0;
}

/**
 * read_angle() - read degrees and minutes
 * @s: text, for example 5920.50
 * @n: number of digits before the decimal point, 2 of them are minutes
 *
 * The sender can replace the last digits by spaces to give an approximate
 * position only. These are read as 0.
 *
 * Return: degrees, or NAN if the format is different.
 */
static double read_angle(const char *s, int n)
{
	char digits[10];
	int i;

	for (i = 0; i < n + 3; i++) {
		if (i == n ? s[i] != '.' :
			     s[i] != ' ' && (s[i] < '0' || s[i] > '9'))
			return NAN;
		digits[i] = s[i] == ' ' ? '0' : s[i];
	}
	digits[i] = 0;
	return from_minutes(atof(digits));
}

/* Uncompressed position: 5920.50N/01803.25E */
static bool read_plain_place(struct packet_entry *p, const char *s)
{
	double lat, lon;

	if (strlen(s) < 18)
		return false;
	lat = read_angle(s, 4);
	lon = read_angle(s + 9, 5);
	if (isnan(lat) || isnan(lon) || (s[7] != 'N' && s[7] != 'S') ||
	    (s[17] != 'E' && s[17] != 'W'))
		return false;
	p->lat = s[7] == 'S' ? -lat : lat;
	p->lon = s[17] == 'W' ? -lon : lon;
	return true;
}

/* Four base 91 digits. */
static double read_base91(const char *s)
{
	double v = 0;
	int i;

	for (i = 0; i < 4; i++)
		v = v * 91 + s[i] - 33;
	return v;
}

/* Compressed position: /YYYYXXXX$ */
static bool read_packed_place(struct packet_entry *p, const char *s)
{
	int i;

	if (strlen(s) < 10)
		return false;
	/* Symbol table or overlay. Weather stations also send "!" and data. */
	if (*s != '/' && *s != '\\' && !(*s >= 'A' && *s <= 'Z') &&
	    !(*s >= 'a' && *s <= 'j'))
		return false;
	for (i = 1; i < 9; i++) {
		if (s[i] < 33 || s[i] > 123)
			return false;
	}
	p->lat = 90 - read_base91(s + 1) / 380926;
	p->lon = -180 + read_base91(s + 5) / 190463;
	return true;
}

/*
 * Position with the data type identifier
 *	! =	position
 *	/ @	timestamp of 7 characters, position
 *	;	object: name of 9 characters, *, timestamp, position
 *	)	item: name of 3 to 9 characters, !, position
 * Deleted objects and items have _ after the name. They have no place.
 */
static void read_place(struct packet_entry *p, const char *s)
{
	size_t n;

	if (*s == '/' || *s == '@') {
		if (strlen(s) < 8)
			return;
		s += 8;
	} else if (*s == '!' || *s == '=') {
		s++;
	} else if (*s == ';') {
		if (strlen(s) < 18 || s[10] != '*')
			return;
		s += 18;
	} else if (*s == ')') {
		n = strcspn(s + 1, "!_");
		if (n < 3 || n > 9 || s[n + 1] != '!')
			return;
		s += n + 2;
	} else {
		return;
	}
	if (!read_plain_place(p, s) && !read_packed_place(p, s))
		return;
	p->has_place = fabs(p->lat) <= 90 && fabs(p->lon) <= 180;
}

/**
 * read_mic_e() - decode a Mic-E position
 * @p: log entry, receives the position
 * @frame: AX.25 frame, the destination address contains the latitude
 * @s: information field, starts with the data type identifier
 * @n: length of @s, bytes
 *
 * Return: false if the frame is not in the Mic-E format.
 */
static bool read_mic_e(struct packet_entry *p, const uint8_t *frame,
		       const uint8_t *s, int n)
{
	struct text info = {
		.buf = p->info,
		.size = sizeof(p->info),
		.len = strlen(p->info),
	};
	int digit[6], i, c, degrees, minutes, speed, course;

	if (n < 9 || !(*s == '`' || *s == '\'' || *s == 0x1c || *s == 0x1d))
		return false;
	for (i = 0; i < 6; i++) {
		c = frame[i] >> 1;
		if (c >= '0' && c <= '9')
			digit[i] = c - '0';
		else if (c >= 'A' && c <= 'J')
			digit[i] = c - 'A';
		else if (c >= 'P' && c <= 'Y')
			digit[i] = c - 'P';
		else if (c == 'K' || c == 'L' || c == 'Z')
			digit[i] = 0;
		else
			return false;
	}
	for (i = 1; i < 7; i++) {
		if (s[i] < 28 || s[i] > 127)
			return false;
	}

	/* P to Z also encode, by position: north, +100 degrees, west. */
	p->lat = digit[0] * 10 + digit[1] +
		 (digit[2] * 10 + digit[3] + digit[4] / 10. + digit[5] / 100.) /
			 60;
	if (frame[3] >> 1 < 'P')
		p->lat = -p->lat;
	degrees = s[1] - 28 + (frame[4] >> 1 >= 'P' ? 100 : 0);
	if (degrees >= 190)
		degrees -= 190;
	else if (degrees >= 180)
		degrees -= 80;
	minutes = (s[2] - 28) % 60;
	p->lon = degrees + (minutes + (s[3] - 28) / 100.) / 60;
	if (frame[5] >> 1 >= 'P')
		p->lon = -p->lon;
	p->has_place = fabs(p->lat) <= 90 && fabs(p->lon) <= 180;

	speed = (s[4] - 28) * 10 + (s[5] - 28) / 10;
	course = (s[5] - 28) % 10 * 100 + s[6] - 28;
	text_add(&info, ", %.0f km/h, %d degrees", speed % 800 * 1.852,
		 course >= 400 ? course - 400 : course);
	/* Symbol code and symbol table, followed by the comment. */
	packet_set_text(p, s + 9, n - 9);
	return true;
}

/* @n: length in bytes, without FCS. */
static void take_frame(const uint8_t *frame, int n)
{
	struct packet_entry p = {
		.at = unix_time(),
		.khz = khz,
		.kind = "APRS",
		.baud = BAUD,
		.crc = CRC_RIGHT,
	};
	struct text info = { .buf = p.info, .size = sizeof(p.info) };
	char from[12], to[12], via[12], line[FRAME_MAX + 1];
	int at = 2 * ADDRESS;

	if (!read_address(frame, to) || !read_address(frame + ADDRESS, from))
		return;
	text_add(&info, "%s to %s", from, to);
	/* The LSB of the last address byte marks the end of the field. */
	while (!(frame[at - 1] & 1) && at + ADDRESS <= n) {
		if (!read_address(frame + at, via))
			return;
		text_add(&info, ", %s", via);
		at += ADDRESS;
	}
	/* Skip control field and PID. */
	at += 2;
	if (at < n && !read_mic_e(&p, frame, frame + at, n - at)) {
		memcpy(line, frame + at, n - at);
		line[n - at] = 0;
		packet_set_text(&p, frame + at, n - at);
		read_place(&p, line);
	}
	packet_set_data(&p, frame, n);
	packet_log_add(&p);
}

static void end_frame(struct aprs_rx *rx)
{
	const int n = rx->bits / 8;
	uint16_t crc;

	/* The first seven bits of the closing flag were stored as data. */
	if (!rx->on || rx->bits % 8 != 7 || n < FRAME_MIN)
		return;
	if (crc_of(rx->frame, n) != CRC_GOOD)
		return;
	crc = rx->frame[n - 1] << 8 | rx->frame[n - 2];
	if (crc == logged_crc && now - logged_at < FS / 4)
		return;
	logged_crc = crc;
	logged_at = now;
	take_frame(rx->frame, n - 2);
}

static void take_bit(struct aprs_rx *rx, bool bit)
{
	uint8_t *byte;
	bool stuffed;

	rx->shift = rx->shift >> 1 | bit << 7;
	if (rx->shift == FLAG) {
		end_frame(rx);
		rx->on = true;
		rx->bits = 0;
		rx->ones = 0;
		return;
	}
	/* Bit stuffing: a 0 after five 1 bits is dropped. */
	stuffed = !bit && rx->ones == 5;
	rx->ones = bit ? rx->ones + 1 : 0;
	if (stuffed)
		return;
	/* Seven consecutive 1 bits: abort. */
	if (rx->ones > 6)
		rx->on = false;
	if (!rx->on)
		return;
	if (rx->bits == 8 * FRAME_MAX) {
		rx->on = false;
		return;
	}
	byte = &rx->frame[rx->bits++ / 8];
	*byte = *byte >> 1 | bit << 7;
}

/*
 * AFSK demodulator
 */

/* Return: magnitude of the tone over the last bit period. */
static float tone_sample(struct tone *t, float v)
{
	static double complex wave[WAVE];
	const int at = now % BIT;
	int i;

	if (wave[0] == 0) {
		for (i = 0; i < WAVE; i++)
			wave[i] = cexp(-2 * I * M_PI * i / WAVE);
	}
	t->sum -= t->part[at];
	t->part[at] = v * wave[now * t->wave % WAVE];
	t->sum += t->part[at];
	return cabs(t->sum);
}

static void take_tones(struct aprs_rx *rx, float low, float high)
{
	const bool is_high = high * rx->gain > low;

	/* Bits are sampled at the center, tone changes belong to clock 0.5. */
	if (is_high != rx->high) {
		rx->high = is_high;
		rx->clock += (.5f - rx->clock) * .25f;
	}
	rx->clock += (float)BAUD / FS;
	if (rx->clock < 1)
		return;
	rx->clock -= 1;
	take_bit(rx, is_high == rx->last);
	rx->last = is_high;
}

/**
 * aprs_feed() - process I/Q samples
 * @iq: samples, 100 kS/s
 * @n: number of samples
 * @middle: center frequency of @iq, kHz
 * @dial: tuned frequency, kHz
 */
void aprs_feed(const int16_t iq[][2], int n, double middle, double dial)
{
	float f, low, high;
	unsigned int k;
	int i;

	khz = dial;
	for (i = 0; i < n; i++, now++) {
		f = channel_sample(&channel, iq[i][0] + I * iq[i][1],
				   dial - middle);
		low = tone_sample(&low_tone, f);
		high = tone_sample(&high_tone, f);
		for (k = 0; k < ARRAY_SIZE(receivers); k++)
			take_tones(&receivers[k], low, high);
	}
}

/*
 * Self-test with synthetic signals and noise
 */

#define TEST_BLOCK 120

/**
 * struct test_tx - modulator
 * @high: gain of the high tone
 * @noise: RMS noise per I/Q component, the signal amplitude is 100
 * @tone: phase of the audio tone
 * @phase: phase of the carrier
 * @part: fraction of a sample carried over from the last bit
 * @is_high: current tone
 * @iq: samples not yet passed to the decoder
 * @n: number of samples in @iq
 */
struct test_tx {
	double high;
	double noise;
	double tone;
	double phase;
	double part;
	bool is_high;
	int16_t iq[TEST_BLOCK][2];
	int n;
};

static double test_noise(double amount)
{
	double v = 0;
	int i;

	for (i = 0; i < 6; i++)
		v += rand() / (double)RAND_MAX - .5;
	return v * 1.414 * amount;
}

static void test_bit(struct test_tx *tx, bool bit)
{
	double hz;

	tx->is_high ^= !bit;
	for (tx->part += (double)FS / BAUD; tx->part >= 1; tx->part--) {
		tx->tone += 2 * M_PI * (tx->is_high ? 2200 : 1200) / FS;
		hz = 2000 * sin(tx->tone) * (tx->is_high ? tx->high : 1);
		tx->phase += 2 * M_PI * (hz + 200) / FS;
		tx->iq[tx->n][0] =
			lrint(100 * cos(tx->phase) + test_noise(tx->noise));
		tx->iq[tx->n][1] =
			lrint(100 * sin(tx->phase) + test_noise(tx->noise));
		if (++tx->n == TEST_BLOCK) {
			aprs_feed(tx->iq, TEST_BLOCK, 0, 0);
			tx->n = 0;
		}
	}
}

/* Send a byte, LSB first. @stuff: insert a 0 after five 1 bits. */
static void test_byte(struct test_tx *tx, uint8_t byte, bool stuff)
{
	static int ones;
	int i;

	for (i = 0; i < 8; i++) {
		test_bit(tx, byte >> i & 1);
		ones = stuff && byte >> i & 1 ? ones + 1 : 0;
		if (ones == 5) {
			test_bit(tx, 0);
			ones = 0;
		}
	}
}

static int test_address(uint8_t *out, const char *call, int number, bool last)
{
	int i;

	for (i = 0; i < 6; i++)
		out[i] = (*call ? *call++ : ' ') << 1;
	out[6] = 0x60 | number << 1 | last;
	return ADDRESS;
}

/**
 * struct test_packet - test case
 * @text: information field
 * @high: gain of the high tone
 * @noise: RMS noise per I/Q component, the signal amplitude is 100
 * @lat: expected latitude, 0: no position
 * @lon: expected longitude
 * @to: destination address, NULL: default
 * @comment: expected text, NULL: same as @text
 */
struct test_packet {
	const char *text;
	double high;
	double noise;
	double lat;
	double lon;
	const char *to;
	const char *comment;
};

static bool test_one(const struct test_packet *t)
{
	struct test_tx tx = { .high = t->high, .noise = t->noise };
	const char *to = t->to ? t->to : "APAT81";
	const char *want = t->comment ? t->comment : t->text;
	const char *text = t->text;
	char way[40];
	const struct packet_entry *p = &packet_log.list[0];
	uint8_t frame[200];
	uint16_t crc;
	int i, n = 0;
	bool ok;

	n += test_address(frame + n, to, 0, false);
	n += test_address(frame + n, "N0CALL", 7, false);
	n += test_address(frame + n, "WIDE1", 1, true);
	frame[n++] = 0x03;
	frame[n++] = 0xf0;
	memcpy(frame + n, text, strlen(text));
	n += strlen(text);
	crc = ~crc_of(frame, n);
	frame[n++] = crc;
	frame[n++] = crc >> 8;

	aprs_reset();
	packet_log.n = 0;
	for (i = 0; i < 40; i++)
		test_byte(&tx, FLAG, false);
	for (i = 0; i < n; i++)
		test_byte(&tx, frame[i], true);
	for (i = 0; i < 4; i++)
		test_byte(&tx, FLAG, false);

	snprintf(way, sizeof(way), "N0CALL-7 to %s, WIDE1-1", to);
	ok = packet_log.n == 1 && !strcmp(p->text, want) &&
	     !strncmp(p->info, way, strlen(way)) &&
	     p->has_place == (t->lat != 0) && fabs(p->lat - t->lat) < .0002 &&
	     fabs(p->lon - t->lon) < .0002;
	printf("%s APRS: %s: %s\n", ok ? "ok  " : "FAIL",
	       packet_log.n ? p->info : "no packet", packet_log.n ? p->text : "");
	return ok;
}

/* No packet may be decoded from 30 s of noise. */
static bool test_silence(void)
{
	int16_t iq[TEST_BLOCK][2];
	int i, k;

	aprs_reset();
	packet_log.n = 0;
	for (i = 0; i < 30 * FS / TEST_BLOCK; i++) {
		for (k = 0; k < TEST_BLOCK; k++) {
			iq[k][0] = lrint(test_noise(100));
			iq[k][1] = lrint(test_noise(100));
		}
		aprs_feed(iq, TEST_BLOCK, 0, 0);
	}
	printf("%s APRS: %u packets in 30 s of noise\n",
	       packet_log.n ? "FAIL" : "ok  ", packet_log.n);
	return !packet_log.n;
}

/* Return: number of failed tests. */
int aprs_test(void)
{
	static const struct test_packet packets[] = {
		{ "!5920.50N/01803.25E>on the road", 1, 20, 59.341667,
		  18.054167, NULL, NULL },
		{ "@291200z5920.50S/01803.25W>", 1.8, 30, -59.341667,
		  -18.054167, NULL, NULL },
		{ "=/5L!!<*e7>7P[ packed", .6, 30, 49.5, -72.75, NULL, NULL },
		{ "!4903.  N/07201.  W-approximate", 1, 20, 49.05, -72.016667,
		  NULL, NULL },
		{ ";LEADER   *092345z4903.50N/07201.75W>", 1, 20, 49.058333,
		  -72.029167, NULL, NULL },
		{ ")AID #2!4903.50N/07201.75WA", 1, 20, 49.058333, -72.029167,
		  NULL, NULL },
		{ ";LEADER   _092345z4903.50N/07201.75W>", 1, 20, 0, 0, NULL,
		  NULL },
		/* Raw data of a weather station, not a position. */
		{ "!!006B00CD0000025D000A2A3D", 1, 20, 0, 0, NULL, NULL },
		{ ":N0CALL   :Hello, \"~~~~\"{1", 1, 40, 0, 0, NULL, NULL },
		/* Mic-E, a real packet known from Dire Wolf. */
		{ "'cZ\177l#H>/]", 1, 20, 42.4315, -71.04983, "ECCU8Y", "]" },
	};
	unsigned int i;
	int bad = 0;

	for (i = 0; i < ARRAY_SIZE(packets); i++)
		bad += !test_one(&packets[i]);
	bad += !test_silence();
	aprs_reset();
	packet_log.n = 0;
	return bad;
}
