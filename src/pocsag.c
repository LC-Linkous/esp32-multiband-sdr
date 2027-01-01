// SPDX-License-Identifier: GPL-3.0-only
/*
 * POCSAG receiver (ITU-R M.584).
 *
 * A preamble is followed by batches of a sync codeword and 16 codewords of
 * 32 bits: address, message with 20 bits of data, or idle. BCH (31,21) and a
 * parity bit permit the correction of two bit errors per codeword.
 *
 * Receivers for 512, 1200 and 2400 baud operate in parallel. The sync codeword
 * provides bit timing, frequency offset and deviation.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "channel.h"
#include "demod.h"
#include "packets.h"
#include "pocsag.h"
#include "util.h"

#define SYNC 0x7cd215d8u
#define IDLE 0x7a89c197u
#define WORDS 16 /* codewords per batch */

/* BCH generator polynomial: x^10 + x^9 + x^8 + x^6 + x^5 + x^3 + 1 */
#define BCH_POLY 0x769

#define RING 16384 /* samples, exceeds a sync codeword at 512 baud */
#define STEPS 16 /* sync search positions per bit */

#define DEV_MIN 1200 /* Hz, nominal: 4500 */
#define DEV_MAX 7000
#define QUALITY_MIN 1.8f

#define MESSAGE_WORDS 128

/**
 * struct match - correlation with the sync codeword at one position
 * @quality: ratio of deviation to RMS error, 0: no match
 * @at: sample index, center of the last bit
 * @mid: frequency offset, center of the two tones, Hz
 * @dev: deviation of a 1 from @mid, Hz. Negative for standard polarity
 */
struct match {
	float quality;
	double at;
	float mid;
	float dev;
};

/**
 * struct page - message being received
 * @on: message in progress
 * @when: time of reception, seconds since 1970
 * @address: address of the pager
 * @function: function bits, 0 to 3, can indicate the message format
 * @word: message codewords, 20 data bits each
 * @n: number of codewords in @word
 * @repaired: number of corrected bits
 * @broken: number of uncorrectable codewords
 */
struct page {
	bool on;
	double when;
	int address;
	int function;
	uint32_t word[MESSAGE_WORDS];
	int n;
	int repaired;
	int broken;
};

/**
 * struct pager_rx - receiver for one baud rate
 * @baud: bits per second
 * @look: next position of the sync search, sample index
 * @best: best match of the current search
 * @reading: synchronized, codewords are being received
 * @sync: match of the sync codeword
 * @at: sample index, center of the last bit
 * @bit: shift register for the current codeword
 * @nbit: number of bits received of the current codeword
 * @word: codewords of the current batch
 * @nword: number of codewords in @word
 * @page: current message
 */
struct pager_rx {
	int baud;
	double look;
	struct match best;
	bool reading;
	struct match sync;
	double at;
	uint32_t bit;
	int nbit;
	uint32_t word[WORDS];
	int nword;
	struct page page;
};

static struct channel channel = { .half = 7500 };
static struct pager_rx receivers[] = {
	{ .baud = 512 },
	{ .baud = 1200 },
	{ .baud = 2400 },
};

/* Prefix sums of the frequency, for the mean over any interval in O(1). */
static double sums[RING];
static double sum;
static long now; /* sample counter */
static double khz; /* tuned frequency */

static void reset_one(struct pager_rx *rx)
{
	const int baud = rx->baud;

	*rx = (struct pager_rx){ .baud = baud, .look = now };
}

/* Discard all state, required after retuning. */
void pocsag_reset(void)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(receivers); i++)
		reset_one(&receivers[i]);
}

/*
 * Codewords
 */

/* BCH check bits for the upper 21 bits of a codeword. */
static uint32_t check_bits(uint32_t word)
{
	uint32_t rest = word & 0xfffff800;
	int bit;

	for (bit = 31; bit > 10; bit--) {
		if (rest >> bit & 1)
			rest ^= (uint32_t)BCH_POLY << (bit - 10);
	}
	return rest & 0x7fe;
}

/* Verify the BCH check bits and the even parity. */
static bool word_ok(uint32_t word)
{
	return check_bits(word) == (word & 0x7fe) &&
	       !(__builtin_popcount(word) & 1);
}

/**
 * repair() - correct up to two bit errors
 * @word: codeword, corrected in place
 *
 * Return: number of corrected bits, or -1 if not correctable.
 */
static int repair(uint32_t *word)
{
	uint32_t one, two;
	int i, k;

	if (word_ok(*word))
		return 0;
	for (i = 0; i < 32; i++) {
		if (word_ok(*word ^ 1u << i)) {
			*word ^= 1u << i;
			return 1;
		}
	}
	for (i = 0; i < 32; i++) {
		one = *word ^ 1u << i;
		for (k = 0; k < i; k++) {
			two = one ^ 1u << k;
			if (word_ok(two)) {
				*word = two;
				return 2;
			}
		}
	}
	return -1;
}

/*
 * Messages
 */

/* Bit @i of the message, in transmission order. */
static int message_bit(const struct page *page, int i)
{
	return page->word[i / 20] >> (19 - i % 20) & 1;
}

/* Character @i with @size bits, LSB first. */
static int message_char(const struct page *page, int i, int size)
{
	int k, c = 0;

	for (k = 0; k < size; k++)
		c |= message_bit(page, i * size + k) << k;
	return c;
}

/* 4-bit numeric format. Return: length without trailing spaces. */
static int read_digits(const struct page *page, char *out)
{
	static const char digits[] = "0123456789*U -)(";
	int n = page->n * 5;
	int i;

	for (i = 0; i < n; i++)
		out[i] = digits[message_char(page, i, 4)];
	while (n && out[n - 1] == ' ')
		n--;
	out[n] = 0;
	return n;
}

/* 7-bit alphanumeric format. Return: length up to the end mark. */
static int read_letters(const struct page *page, char *out)
{
	const int max = page->n * 20 / 7;
	int i, c;

	for (i = 0; i < max; i++) {
		c = message_char(page, i, 7);
		/* NUL, ETX, EOT and ETB pad the last codeword. */
		if (!c || c == 3 || c == 4 || c == 23)
			break;
		out[i] = c;
	}
	out[i] = 0;
	return i;
}

static bool all_readable(const char *s)
{
	for (; *s; s++) {
		if ((*s < 32 || *s == 127) && *s != '\n' && *s != '\r')
			return false;
	}
	return true;
}

/**
 * is_text() - select the alphanumeric or the numeric format
 * @page: message
 * @digits: message decoded as numeric
 * @letters: message decoded as alphanumeric
 *
 * The format is not transmitted. Function 0 usually means numeric, function 3
 * alphanumeric. This is overridden if the result is implausible.
 *
 * Return: true for alphanumeric.
 */
static bool is_text(const struct page *page, const char *digits,
		    const char *letters)
{
	const bool only_digits = strspn(digits, "0123456789 -") ==
				 strlen(digits);
	const bool readable = *letters && all_readable(letters);

	if (page->function == 0)
		return readable && !only_digits;
	return readable || !only_digits;
}

/* Log the current message. */
static void finish_page(struct pager_rx *rx)
{
	char digits[MESSAGE_WORDS * 5 + 1], letters[MESSAGE_WORDS * 3 + 1];
	struct page *page = &rx->page;
	struct packet_entry p = {
		.at = page->when,
		.khz = khz + rx->sync.mid / 1e3,
		.kind = "POCSAG",
		.baud = rx->baud,
		.dev = fabsf(rx->sync.dev),
		.crc = page->broken ? CRC_UNKNOWN : CRC_RIGHT,
	};
	struct text info = { .buf = p.info, .size = sizeof(p.info) };
	const char *text = "";
	int i;

	if (!page->on)
		return;
	page->on = false;

	text_add(&info, "to %07d, function %d", page->address, page->function);
	if (page->n) {
		read_digits(page, digits);
		read_letters(page, letters);
		text = is_text(page, digits, letters) ? letters : digits;
	} else {
		text_add(&info, ", tone only");
	}
	if (page->repaired)
		text_add(&info, ", %d bits corrected", page->repaired);
	if (page->broken)
		text_add(&info, ", %d codewords invalid", page->broken);
	packet_set_text(&p, (const uint8_t *)text, strlen(text));

	for (i = 0; i < page->n * 20 && i < PACKET_BYTES * 8; i++)
		p.data[i / 8] |= message_bit(page, i) << (7 - i % 8);
	p.bits = i;
	packet_log_add(&p);
}

/* @frame: position in the batch, 0 to 7, the lower 3 bits of the address. */
static void take_address(struct pager_rx *rx, uint32_t word, int frame)
{
	finish_page(rx);
	rx->page = (struct page){
		.on = true,
		.when = unix_time(),
		.address = (word >> 13 & 0x3ffff) << 3 | frame,
		.function = word >> 11 & 3,
	};
}

/**
 * take_batch() - decode the 16 codewords after a sync codeword
 * @rx: receiver
 *
 * Return: false if fewer than half of the codewords have at most one bit error.
 */
static bool take_batch(struct pager_rx *rx)
{
	struct page *page = &rx->page;
	int wrong[WORDS];
	int i, good = 0;
	uint32_t word;

	/*
	 * Approx. 26% of random words are within two bit errors of a codeword,
	 * therefore only words with at most one error count as valid.
	 */
	for (i = 0; i < WORDS; i++) {
		wrong[i] = repair(&rx->word[i]);
		good += wrong[i] == 0 || wrong[i] == 1;
	}
	if (good < WORDS / 2)
		return false;

	for (i = 0; i < WORDS; i++) {
		word = rx->word[i];
		if (wrong[i] >= 0 && word == IDLE) {
			finish_page(rx);
			continue;
		}
		/*
		 * Within a message, a word with two errors is more likely a
		 * damaged part of the message than the address of another one.
		 */
		if (wrong[i] == 2 && !(word >> 31) && page->on)
			wrong[i] = -1;
		if (wrong[i] >= 0 && !(word >> 31)) {
			take_address(rx, word, i / 2);
			page->repaired += wrong[i];
			continue;
		}
		if (!page->on || page->n == MESSAGE_WORDS)
			continue;
		page->word[page->n++] = word >> 11 & 0xfffff;
		if (wrong[i] < 0)
			page->broken++;
		else
			page->repaired += wrong[i];
	}
	return true;
}

/*
 * Bit synchronization
 */

/* Mean frequency around @t. The interval must end before the last sample. */
static float mean_at(double t, double width)
{
	const int n = lrint(width);
	const long from = lrint(t - width / 2);

	return (sums[(from + n) % RING] - sums[from % RING]) / n;
}

/**
 * try_sync() - correlate with the sync codeword
 * @rx: receiver
 * @at: sample index, center of the last bit
 *
 * Return: match, @quality is 0 if the deviation is out of range.
 */
static struct match try_sync(const struct pager_rx *rx, double at)
{
	const double clock = (double)FS / rx->baud;
	const int ones = __builtin_popcount(SYNC);
	struct match m = { .at = at };
	float v[32], high = 0, low = 0, noise = 0, off;
	int i;

	for (i = 0; i < 32; i++) {
		v[i] = mean_at(at - i * clock, clock * .8);
		if (SYNC >> i & 1)
			high += v[i] / ones;
		else
			low += v[i] / (32 - ones);
	}
	m.mid = (high + low) / 2;
	m.dev = (high - low) / 2;
	if (fabsf(m.dev) < DEV_MIN || fabsf(m.dev) > DEV_MAX)
		return m;
	for (i = 0; i < 32; i++) {
		off = v[i] - (SYNC >> i & 1 ? high : low);
		noise += off * off / 32;
	}
	m.quality = fabsf(m.dev) / sqrtf(noise + 1);
	return m;
}

/* Search for the sync codeword, use the best match within half a bit. */
static void search(struct pager_rx *rx)
{
	const double clock = (double)FS / rx->baud;
	struct match m;

	for (; rx->look + clock < now; rx->look += clock / STEPS) {
		if (rx->look < 33 * clock)
			continue;
		m = try_sync(rx, rx->look);
		if (m.quality > QUALITY_MIN && m.quality > rx->best.quality)
			rx->best = m;
		if (rx->best.quality && rx->look > rx->best.at + clock / 2) {
			rx->reading = true;
			rx->sync = rx->best;
			rx->at = rx->best.at;
			rx->best.quality = 0;
			rx->bit = SYNC;
			rx->nbit = 0;
			rx->nword = 0;
			return;
		}
	}
}

static void stop_reading(struct pager_rx *rx)
{
	finish_page(rx);
	rx->reading = false;
	rx->look = rx->at;
}

static void take_word(struct pager_rx *rx)
{
	if (rx->nword < WORDS) {
		rx->word[rx->nword++] = rx->bit;
		if (rx->nword == WORDS && !take_batch(rx))
			stop_reading(rx);
		return;
	}
	/* A sync codeword or the end of transmission follows each batch. */
	rx->nword = 0;
	if (__builtin_popcount(rx->bit ^ SYNC) > 6)
		stop_reading(rx);
}

/* Process all bits that are completely received. */
static void read_bits(struct pager_rx *rx)
{
	const double clock = (double)FS / rx->baud;
	const struct match *sync = &rx->sync;
	float v, edge;
	bool bit;

	while (rx->reading && rx->at + 2 * clock < now) {
		rx->at += clock;
		v = (mean_at(rx->at, clock * .8) - sync->mid) / sync->dev;
		bit = v > 0;

		/* Clock recovery: at a bit transition the mean must be @mid. */
		if (bit != (rx->bit & 1)) {
			edge = mean_at(rx->at - clock / 2, clock / 2);
			edge = clamp((edge - sync->mid) / sync->dev, -1, 1);
			rx->at -= clock * .03 * (bit ? edge : -edge);
		}
		rx->bit = rx->bit << 1 | bit;
		if (++rx->nbit == 32) {
			rx->nbit = 0;
			take_word(rx);
		}
	}
}

/**
 * pocsag_feed() - process I/Q samples
 * @iq: samples, 100 kS/s
 * @n: number of samples
 * @middle: center frequency of @iq, kHz
 * @dial: tuned frequency, kHz
 */
void pocsag_feed(const int16_t iq[][2], int n, double middle, double dial)
{
	struct pager_rx *rx;
	unsigned int k;
	int i;

	khz = dial;
	for (i = 0; i < n; i++) {
		sums[now % RING] = sum;
		sum += channel_sample(&channel, iq[i][0] + I * iq[i][1],
				      dial - middle);
		now++;
	}
	for (k = 0; k < ARRAY_SIZE(receivers); k++) {
		rx = &receivers[k];
		if (rx->reading)
			read_bits(rx);
		else
			search(rx);
	}
}

/*
 * Self-test with synthetic signals, noise and bit errors
 */

#define TEST_BLOCK 120
#define TEST_NOISE 40 /* RMS per I/Q component, the signal amplitude is 100 */

/**
 * struct test_page - test message
 * @address: address of the pager
 * @function: function bits, 0 to 3
 * @letters: alphanumeric, not numeric
 * @text: message, NULL: tone only
 */
struct test_page {
	int address;
	int function;
	bool letters;
	const char *text;
};

/**
 * struct test_tx - modulator
 * @baud: bits per second
 * @dev: deviation of a 1, Hz
 * @phase: phase of the carrier
 * @part: fraction of a sample carried over from the last bit
 * @iq: samples not yet passed to the decoder
 * @n: number of samples in @iq
 */
struct test_tx {
	int baud;
	double dev;
	double phase;
	double part;
	int16_t iq[TEST_BLOCK][2];
	int n;
};

static double test_noise(void)
{
	double v = 0;
	int i;

	for (i = 0; i < 6; i++)
		v += rand() / (double)RAND_MAX - .5;
	return v * 1.414 * TEST_NOISE;
}

static void test_bit(struct test_tx *tx, bool bit)
{
	for (tx->part += (double)FS / tx->baud; tx->part >= 1; tx->part--) {
		tx->phase += 2 * M_PI * (bit ? tx->dev : -tx->dev) / FS;
		tx->iq[tx->n][0] = lrint(100 * cos(tx->phase) + test_noise());
		tx->iq[tx->n][1] = lrint(100 * sin(tx->phase) + test_noise());
		if (++tx->n == TEST_BLOCK) {
			pocsag_feed(tx->iq, TEST_BLOCK, 0, 0);
			tx->n = 0;
		}
	}
}

/* Add BCH check bits and parity. */
static uint32_t test_word(uint32_t word)
{
	word |= check_bits(word);
	return word | (__builtin_popcount(word) & 1);
}

/* The 20 data bits of message codeword @w. */
static uint32_t test_part(const struct test_page *page, int w)
{
	static const char digits[] = "0123456789*U -)(";
	const int size = page->letters ? 7 : 4;
	const int len = strlen(page->text);
	uint32_t v = 0;
	int i, k, c;

	for (i = w * 20; i < w * 20 + 20; i++) {
		k = i / size;
		if (page->letters)
			c = k < len ? page->text[k] : 0;
		else
			c = k < len ? strchr(digits, page->text[k]) - digits :
				      12;
		v = v << 1 | (c >> i % size & 1);
	}
	return v;
}

/* Encode a page. Return: number of codewords, a multiple of WORDS. */
static int test_encode(const struct test_page *page, uint32_t *word)
{
	const int len = page->text ? strlen(page->text) : 0;
	const int parts = (len * (page->letters ? 7 : 4) + 19) / 20;
	const int first = page->address % 8 * 2;
	const int n = (first + 1 + parts + WORDS) / WORDS * WORDS;
	int i;

	for (i = 0; i < n; i++)
		word[i] = IDLE;
	word[first] = test_word((uint32_t)(page->address >> 3) << 13 |
				page->function << 11);
	for (i = 0; i < parts; i++)
		word[first + 1 + i] =
			test_word(1u << 31 | test_part(page, i) << 11);
	return n;
}

/* Replaces the codeword at TEST_DAMAGED if not 0. */
#define TEST_DAMAGED 20
static uint32_t test_damage;

static void test_send(struct test_tx *tx, const struct test_page *page)
{
	uint32_t word[256], v;
	int i, k;
	const int n = test_encode(page, word);

	for (i = 0; i < 576; i++)
		test_bit(tx, !(i & 1));
	for (i = 0; i < n; i++) {
		for (k = 31; k >= 0 && i % WORDS == 0; k--)
			test_bit(tx, SYNC >> k & 1);
		/* Two bit errors in every third codeword. */
		v = i % 3 ? word[i] : word[i] ^ 1u << i % 31 ^ 1u << 31;
		if (test_damage && i == TEST_DAMAGED)
			v = test_damage;
		for (k = 31; k >= 0; k--)
			test_bit(tx, v >> k & 1);
	}
	/* Random bits after the last batch. */
	for (i = 0; i < 100; i++)
		test_bit(tx, rand() & 1);
}

static bool test_one(int baud, double dev, const struct test_page *page)
{
	struct test_tx tx = { .baud = baud, .dev = dev };
	const struct packet_entry *p = &packet_log.list[0];
	const char *want = page->text ? page->text : "";
	char to[20];
	bool ok;

	pocsag_reset();
	packet_log.n = 0;
	test_send(&tx, page);
	snprintf(to, sizeof(to), "to %07d", page->address);
	ok = packet_log.n == 1 && !strcmp(p->text, want) &&
	     !strncmp(p->info, to, strlen(to));
	printf("%s POCSAG: %d baud, %s: %.40s\n", ok ? "ok  " : "FAIL", baud,
	       packet_log.n ? p->info : "no packet", packet_log.n ? p->text : "");
	return ok;
}

/* A damaged codeword that resembles an address must not split the message. */
static bool test_split(const struct test_page *page)
{
	struct test_tx tx = { .baud = 1200, .dev = -4500 };
	const struct packet_entry *p = &packet_log.list[0];
	bool ok;

	pocsag_reset();
	packet_log.n = 0;
	test_damage = test_word(12345u << 13) ^ 1 << 5 ^ 1 << 20;
	test_send(&tx, page);
	test_damage = 0;
	ok = packet_log.n == 1 && p->crc == CRC_UNKNOWN &&
	     strstr(p->info, "1 codewords invalid");
	printf("%s POCSAG: damaged codeword within a message: %s\n",
	       ok ? "ok  " : "FAIL", packet_log.n ? p->info : "no packet");
	return ok;
}

/* No message may be decoded from 30 s of noise. */
static bool test_silence(void)
{
	int16_t iq[TEST_BLOCK][2];
	int i, k;

	pocsag_reset();
	packet_log.n = 0;
	for (i = 0; i < 30 * FS / TEST_BLOCK; i++) {
		for (k = 0; k < TEST_BLOCK; k++) {
			iq[k][0] = lrint(test_noise());
			iq[k][1] = lrint(test_noise());
		}
		pocsag_feed(iq, TEST_BLOCK, 0, 0);
	}
	printf("%s POCSAG: %u messages in 30 s of noise\n",
	       packet_log.n ? "FAIL" : "ok  ", packet_log.n);
	return !packet_log.n;
}

/* Return: number of failed tests. */
int pocsag_test(void)
{
	static const struct test_page text = {
		1234567,
		3,
		true,
		"This message is longer than one batch, so it needs more than one sync word. \"Quotes\" too.",
	};
	static const struct test_page number = { 8, 0, false, "08-123 456" };
	static const struct test_page beep = { 2007, 1, false, NULL };
	int bad = 0;

	bad += !test_one(512, -4500, &text);
	bad += !test_one(1200, -4500, &text);
	bad += !test_one(2400, -4500, &text);
	bad += !test_one(1200, 4500, &number);
	bad += !test_one(1200, -2500, &beep);
	bad += !test_split(&text);
	bad += !test_silence();
	pocsag_reset();
	packet_log.n = 0;
	return bad;
}
