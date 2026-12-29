// SPDX-License-Identifier: GPL-3.0-only
/*
 * DMR channel coding, ETSI TS 102 361-1, annex B.
 *
 * The low burst rate permits exhaustive search: over all codewords for the
 * short block codes, over all single bit errors for the Hamming codes.
 */
#include <math.h>
#include <string.h>

#include "dmr_fec.h"
#include "util.h"

/* MSB first. */
uint32_t bits_get(const uint8_t *bit, int n)
{
	uint32_t v = 0;

	while (n--)
		v = v << 1 | *bit++;
	return v;
}

void bits_put(uint8_t *bit, uint32_t v, int n)
{
	while (n--)
		*bit++ = v >> n & 1;
}

static void to_bytes(const uint8_t *bit, uint8_t *bytes, int n)
{
	int i;

	for (i = 0; i < n; i++)
		bytes[i] = bits_get(bit + 8 * i, 8);
}

static void to_bits(const uint8_t *bytes, uint8_t *bit, int n)
{
	int i;

	for (i = 0; i < n; i++)
		bits_put(bit + 8 * i, bytes[i], 8);
}

/*
 * Short block codes. A codeword is the XOR of the generator matrix rows
 * selected by the bits of the value. Row 0 belongs to the LSB.
 */

struct short_code {
	int bits; /* length of the value */
	int errors; /* correctable bit errors */
	uint32_t row[8];
};

/* Golay (20,8): slot type, i.e. color code and data type */
static const struct short_code golay = {
	8,
	3,
	{ 0x018eb, 0x0293e, 0x04a97, 0x08dc6, 0x10367, 0x206cd, 0x40d99,
	  0x803da },
};

/* Quadratic residue (16,7): EMB field of voice bursts */
static const struct short_code residue = {
	7,
	2,
	{ 0x0273, 0x04e5, 0x09c9, 0x11e2, 0x21b7, 0x411e, 0x804f },
};

static uint32_t short_encode(const struct short_code *code, int value)
{
	uint32_t word = 0;
	int i;

	for (i = 0; i < code->bits; i++) {
		if (value >> i & 1)
			word ^= code->row[i];
	}
	return word;
}

/* Return: value, or -1 if there are too many bit errors. */
static int short_decode(const struct short_code *code, uint32_t word)
{
	int value;

	for (value = 0; value < 1 << code->bits; value++) {
		if (__builtin_popcount(word ^ short_encode(code, value)) <=
		    code->errors)
			return value;
	}
	return -1;
}

/* @bit: 20 bits. Return: color code * 16 + data type, or -1. */
int dmr_slot_type(const uint8_t *bit)
{
	return short_decode(&golay, bits_get(bit, 20));
}

/* @bit: 16 bits. Return: color code * 8 + encrypted * 4 + LCSS, or -1. */
int dmr_emb(const uint8_t *bit)
{
	return short_decode(&residue, bits_get(bit, 16));
}

uint32_t dmr_slot_type_word(int color, int type)
{
	return short_encode(&golay, color << 4 | type);
}

uint32_t dmr_emb_word(int color, int lcss)
{
	return short_encode(&residue, color << 3 | lcss);
}

/*
 * Hamming codes. Each check bit is the XOR of a subset of the data bits.
 */

struct hamming {
	int data;
	int checks;
	uint16_t check[5]; /* bit i: data bit i is included */
};

static const struct hamming hamming_15_11 = {
	11,
	4,
	{ 0x1af, 0x35e, 0x6bc, 0x4d7 },
};

static const struct hamming hamming_13_9 = {
	9,
	4,
	{ 0x06b, 0x0d7, 0x1af, 0x135 },
};

static const struct hamming hamming_16_11 = {
	11,
	5,
	{ 0x1af, 0x35e, 0x6bc, 0x4d7, 0x765 },
};

/* Return: mask of failed checks. @step: distance between bits in memory. */
static int syndrome(const struct hamming *h, const uint8_t *bit, int step)
{
	int c, i, wrong, all = 0;

	for (c = 0; c < h->checks; c++) {
		wrong = bit[(h->data + c) * step];
		for (i = 0; i < h->data; i++)
			wrong ^= h->check[c] >> i & bit[i * step];
		all |= (wrong & 1) << c;
	}
	return all;
}

/* Correct one bit error. Return: false if the syndrome is not correctable. */
static bool hamming_fix(const struct hamming *h, uint8_t *bit, int step)
{
	const int wrong = syndrome(h, bit, step);
	int i, c, single;

	if (!wrong)
		return true;
	for (i = 0; i < h->data + h->checks; i++) {
		single = 0;
		if (i >= h->data)
			single = 1 << (i - h->data);
		for (c = 0; c < h->checks && i < h->data; c++)
			single |= (h->check[c] >> i & 1) << c;
		if (single == wrong) {
			bit[i * step] ^= 1;
			return true;
		}
	}
	return false;
}

static void hamming_encode(const struct hamming *h, uint8_t *bit, int step)
{
	const int wrong = syndrome(h, bit, step);
	int c;

	for (c = 0; c < h->checks; c++)
		bit[(h->data + c) * step] ^= wrong >> c & 1;
}

/*
 * Block product turbo code BPTC (196,96): 13 rows of 15 bits, interleaved. Data
 * rows are Hamming (15,11) codewords, columns are Hamming (13,9) codewords.
 */

#define BPTC_ROWS 13
#define BPTC_COLS 15
#define BPTC_DATA_ROWS 9

/* @t: start of the matrix, its first three bits are reserved. */
static bool bptc_clean(const uint8_t *t)
{
	int i;

	for (i = 0; i < BPTC_COLS; i++) {
		if (syndrome(&hamming_13_9, t + i, BPTC_COLS))
			return false;
	}
	for (i = 0; i < BPTC_DATA_ROWS; i++) {
		if (syndrome(&hamming_15_11, t + i * BPTC_COLS, 1))
			return false;
	}
	return true;
}

/**
 * dmr_bptc() - decode BPTC (196,96)
 * @info: DMR_INFO bits, as received
 * @bytes: result, 12 bytes
 *
 * Return: false if bit errors remain.
 */
bool dmr_bptc(const uint8_t *info, uint8_t *bytes)
{
	uint8_t all[DMR_INFO], data[96];
	uint8_t *t = all + 1;
	int i, r, turn, n = 0;

	for (i = 0; i < DMR_INFO; i++)
		all[i] = info[i * 181 % DMR_INFO];

	/* Iterate: row and column decoding correct different error patterns. */
	for (turn = 0; turn < 5 && !bptc_clean(t); turn++) {
		for (i = 0; i < BPTC_COLS; i++)
			hamming_fix(&hamming_13_9, t + i, BPTC_COLS);
		for (r = 0; r < BPTC_DATA_ROWS; r++)
			hamming_fix(&hamming_15_11, t + r * BPTC_COLS, 1);
	}

	for (r = 0; r < BPTC_DATA_ROWS; r++) {
		for (i = r ? 0 : 3; i < 11; i++)
			data[n++] = t[r * BPTC_COLS + i];
	}
	to_bytes(data, bytes, 12);
	return bptc_clean(t);
}

void dmr_bptc_encode(const uint8_t *bytes, uint8_t *info)
{
	uint8_t all[DMR_INFO] = { 0 }, data[96];
	uint8_t *t = all + 1;
	int i, r, n = 0;

	to_bits(bytes, data, 12);
	for (r = 0; r < BPTC_DATA_ROWS; r++) {
		for (i = r ? 0 : 3; i < 11; i++)
			t[r * BPTC_COLS + i] = data[n++];
		hamming_encode(&hamming_15_11, t + r * BPTC_COLS, 1);
	}
	for (i = 0; i < BPTC_COLS; i++)
		hamming_encode(&hamming_13_9, t + i, BPTC_COLS);
	for (i = 0; i < DMR_INFO; i++)
		info[i * 181 % DMR_INFO] = all[i];
}

/*
 * Embedded LC: 8 rows of 16 bits, sent by columns in four fragments. The first
 * 7 rows are Hamming (16,11) codewords, the last row is the column parity.
 */

#define EMBEDDED_ROWS 8
#define EMBEDDED_COLS 16

/* LC bits per row. Rows 2 to 6 also hold one checksum bit each. */
static int embedded_width(int row)
{
	return row < 2 ? 11 : 10;
}

/* 5-bit checksum: sum of all bytes modulo 31. */
static int crc5(const uint8_t *bytes)
{
	int i, sum = 0;

	for (i = 0; i < 9; i++)
		sum += bytes[i];
	return sum % 31;
}

/**
 * dmr_embedded_lc() - decode the embedded LC of a voice superframe
 * @raw: 128 bits, from four bursts
 * @bytes: result, 9 bytes
 *
 * Return: false if there are uncorrectable errors or the checksum is wrong.
 */
bool dmr_embedded_lc(const uint8_t *raw, uint8_t *bytes)
{
	uint8_t t[EMBEDDED_ROWS][EMBEDDED_COLS], data[72];
	int i, r, n = 0, sum = 0, odd;

	for (i = 0; i < EMBEDDED_ROWS * EMBEDDED_COLS; i++)
		t[i % EMBEDDED_ROWS][i / EMBEDDED_ROWS] = raw[i];
	for (r = 0; r < EMBEDDED_ROWS - 1; r++) {
		if (!hamming_fix(&hamming_16_11, t[r], 1))
			return false;
	}
	for (i = 0; i < EMBEDDED_COLS; i++) {
		odd = 0;
		for (r = 0; r < EMBEDDED_ROWS; r++)
			odd ^= t[r][i];
		if (odd)
			return false;
	}

	for (r = 0; r < EMBEDDED_ROWS - 1; r++) {
		for (i = 0; i < embedded_width(r); i++)
			data[n++] = t[r][i];
		if (r >= 2)
			sum = sum << 1 | t[r][10];
	}
	to_bytes(data, bytes, 9);
	return sum == crc5(bytes);
}

void dmr_embedded_lc_encode(const uint8_t *bytes, uint8_t *raw)
{
	uint8_t t[EMBEDDED_ROWS][EMBEDDED_COLS] = { { 0 } }, data[72];
	const int sum = crc5(bytes);
	int i, r, n = 0;

	to_bits(bytes, data, 9);
	for (r = 0; r < EMBEDDED_ROWS - 1; r++) {
		for (i = 0; i < embedded_width(r); i++)
			t[r][i] = data[n++];
		if (r >= 2)
			t[r][10] = sum >> (6 - r) & 1;
		hamming_encode(&hamming_16_11, t[r], 1);
		for (i = 0; i < EMBEDDED_COLS; i++)
			t[EMBEDDED_ROWS - 1][i] ^= t[r][i];
	}
	for (i = 0; i < EMBEDDED_ROWS * EMBEDDED_COLS; i++)
		raw[i] = t[i % EMBEDDED_ROWS][i / EMBEDDED_ROWS];
}

/*
 * Rate 3/4 trellis code: each tribit selects a constellation point, a pair of
 * symbols. The state is the previous tribit and selects the subset of 8 out of
 * 16 points.
 */

#define STATES 8

static const uint8_t trellis_point[STATES][8] = {
	{ 0, 8, 4, 12, 2, 10, 6, 14 }, { 4, 12, 2, 10, 6, 14, 0, 8 },
	{ 1, 9, 5, 13, 3, 11, 7, 15 }, { 5, 13, 3, 11, 7, 15, 1, 9 },
	{ 3, 11, 7, 15, 1, 9, 5, 13 }, { 7, 15, 1, 9, 5, 13, 3, 11 },
	{ 2, 10, 6, 14, 0, 8, 4, 12 }, { 6, 14, 0, 8, 4, 12, 2, 10 },
};

static const int8_t point_symbols[16][2] = {
	{ 1, -1 },  { -1, -1 }, { 3, -3 }, { -3, -3 }, { -3, -1 }, { 3, -1 },
	{ -1, -3 }, { 1, -3 },	{ -3, 3 }, { 3, 3 },   { -1, 1 },  { 1, 1 },
	{ 1, 3 },   { -1, 3 },	{ 3, 1 },  { -3, 1 },
};

/* Deinterleaver. Return: index of the symbol sent at position @i. */
static int trellis_place(int i)
{
	static const int start[] = { 0, 26, 50, 74, 98 };
	int part = 0;

	while (i >= start[part + 1])
		part++;
	i -= start[part];
	return i / 2 * 8 + part * 2 + i % 2;
}

/**
 * dmr_trellis() - decode a rate 3/4 burst
 * @symbol: 98 information symbols, nominally -3 to 3
 * @bytes: result, 18 bytes
 *
 * Soft decision Viterbi decoder.
 *
 * Return: squared Euclidean distance to the decoded path, 0 is ideal, approx.
 * 100 for noise.
 */
int dmr_trellis(const float *symbol, uint8_t *bytes)
{
	float s[2 * DMR_POINTS], cost[STATES], next[STATES], c, a, b;
	uint8_t from[DMR_POINTS][STATES] = { { 0 } }, data[3 * DMR_POINTS];
	int i, k, old, state;
	const int8_t *point;

	for (i = 0; i < 2 * DMR_POINTS; i++)
		s[trellis_place(i)] = symbol[i];

	for (k = 0; k < STATES; k++)
		cost[k] = k ? 1e6f : 0;
	for (i = 0; i < DMR_POINTS; i++) {
		for (k = 0; k < STATES; k++) {
			next[k] = 1e9f;
			for (old = 0; old < STATES; old++) {
				point = point_symbols[trellis_point[old][k]];
				a = s[2 * i] - point[0];
				b = s[2 * i + 1] - point[1];
				c = cost[old] + a * a + b * b;
				if (c < next[k]) {
					next[k] = c;
					from[i][k] = old;
				}
			}
		}
		memcpy(cost, next, sizeof(cost));
	}

	/* The final tribit is always 0. */
	state = 0;
	for (i = DMR_POINTS - 1; i >= 0; i--) {
		bits_put(data + 3 * i, state, 3);
		state = from[i][state];
	}
	to_bytes(data, bytes, 18);
	return lrintf(cost[0]);
}

void dmr_trellis_encode(const uint8_t *bytes, uint8_t *info)
{
	int8_t s[2 * DMR_POINTS];
	uint8_t data[3 * DMR_POINTS] = { 0 };
	int i, v, state = 0;
	const int8_t *point;

	to_bits(bytes, data, 18);
	for (i = 0; i < DMR_POINTS; i++) {
		v = bits_get(data + 3 * i, 3);
		point = point_symbols[trellis_point[state][v]];
		s[2 * i] = point[0];
		s[2 * i + 1] = point[1];
		state = v;
	}
	for (i = 0; i < 2 * DMR_POINTS; i++) {
		v = s[trellis_place(i)];
		info[2 * i] = v < 0;
		info[2 * i + 1] = v == 3 || v == -3;
	}
}

/*
 * RS and CRC
 */

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;

	for (; b; b >>= 1) {
		if (b & 1)
			r ^= a;
		a = a << 1 ^ (a & 0x80 ? 0x1d : 0);
	}
	return r;
}

/* Reed-Solomon (12,9): 3 parity bytes for the 9 bytes of a full LC. */
void dmr_lc_parity(const uint8_t *bytes, uint8_t *parity)
{
	uint8_t first;
	int i;

	memset(parity, 0, 3);
	for (i = 0; i < 9; i++) {
		first = bytes[i] ^ parity[0];
		parity[0] = parity[1] ^ gf_mul(first, 0x0e);
		parity[1] = parity[2] ^ gf_mul(first, 0x38);
		parity[2] = gf_mul(first, 0x40);
	}
}

/* @bytes: 12 bytes. @mask: parity mask of the data type. */
bool dmr_lc_ok(const uint8_t *bytes, uint8_t mask)
{
	uint8_t parity[3];
	int i;

	dmr_lc_parity(bytes, parity);
	for (i = 0; i < 3; i++) {
		if (bytes[9 + i] != (parity[i] ^ mask))
			return false;
	}
	return true;
}

/* CRC-CCITT, initial value 0, inverted. */
uint16_t dmr_crc16(const uint8_t *bytes, int n)
{
	unsigned int crc = 0;
	int i;

	while (n--) {
		crc ^= *bytes++ << 8;
		for (i = 0; i < 8; i++)
			crc = crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1;
	}
	return ~crc;
}

/*
 * CRC-9 of a confirmed data block, inverted. Covers the data, followed by the
 * 7-bit serial number, although the latter is sent first.
 */
uint16_t dmr_crc9(const uint8_t *block, int n)
{
	unsigned int crc = 0, bit;
	int i;

	for (i = 16; i < 8 * n + 7; i++) {
		if (i < 8 * n)
			bit = block[i / 8] >> (7 - i % 8) & 1;
		else
			bit = block[0] >> (7 - (i - 8 * n)) & 1;
		bit ^= crc >> 8 & 1;
		crc = (crc << 1 & 0x1ff) ^ (bit ? 0x059 : 0);
	}
	return ~crc & 0x1ff;
}

/* CRC-32 of a packet. The bytes of each 16-bit word are swapped. */
uint32_t dmr_crc32(const uint8_t *bytes, int n)
{
	uint32_t crc = 0;
	int i, k;

	for (i = 0; i < n; i++) {
		crc ^= (uint32_t)bytes[i ^ 1] << 24;
		for (k = 0; k < 8; k++)
			crc = crc >> 31 ? crc << 1 ^ 0x04c11db7 : crc << 1;
	}
	return crc;
}
