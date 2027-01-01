// SPDX-License-Identifier: GPL-3.0-only
/*
 * DMR receiver (ETSI TS 102 361-1): physical layer, bursts and voice calls.
 *
 * 4FSK at 4800 symbols/s, two TDMA slots of 30 ms. A burst has 132 symbols, its
 * center holds a sync word of 24 symbols. In a voice superframe only the first
 * of six bursts carries a sync word, the others carry the EMB field and a
 * fragment of the embedded link control (LC) in its place.
 *
 * Calls, talker aliases, positions and data are decoded here and in dmr_data.c.
 * Voice is AMBE+2, see voice.c.
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "channel.h"
#include "demod.h"
#include "dmr.h"
#include "dmr_data.h"
#include "dmr_fec.h"
#include "packets.h"
#include "util.h"
#include "voice.h"

#define BAUD 4800
#define CLOCK ((double)FS / BAUD) /* samples per symbol */

#define BURST_BITS 264
#define BURST_SYMBOLS 132
#define SYNC_SYMBOLS 24
#define SYNC_AT 54 /* symbols before the sync word */
#define CACH_SYMBOLS 12 /* precede each burst of a repeater */

#define FRAME_SAMPLES 6000 /* 60 ms, period of a slot */
#define SUPERFRAME 6 /* bursts, the first one has a sync word */

#define RING 16384 /* samples */
/* Sync word, second half of the burst and 2 symbols of margin. */
#define LAG ((int)((SYNC_SYMBOLS + SYNC_AT + 2) * CLOCK))

#define FIT_MIN .86f /* correlation coefficient */
#define DEV_MIN 1200 /* Hz, nominal: 1944 */
#define DEV_MAX 2900

#define QUIET FS /* samples without a burst until a slot is released: 1 s */

/* Full link control opcode (FLCO). */
enum {
	LC_GROUP = 0,
	LC_PRIVATE = 3,
	LC_ALIAS = 4, /* talker alias header, 5 to 7: further blocks */
	LC_ALIAS_END = 7,
	LC_GPS = 8,
};

/**
 * struct sync_word - sync word of data bursts
 * @word: 48 bits, all symbols are +3 or -3. The inverted symbols mark voice
 * @slot: TDMA slot indicated by the sync word, 0: not indicated
 * @repeater: sent by a base station, not by a mobile station
 */
struct sync_word {
	uint64_t word;
	int slot;
	bool repeater;
};

static const struct sync_word sync_words[] = {
	{ 0xdff57d75df5d, 0, true },
	{ 0xd5d7f77fd757, 0, false },
	{ 0xf7fdd5ddfd55, 1, false },
	{ 0xd7557f5ff7f5, 2, false },
};

/**
 * struct match - detected sync word
 * @fit: absolute correlation coefficient, 0 to 1
 * @at: sample index of the first sync symbol
 * @sync: sync word with the highest correlation
 * @voice: voice burst, not data
 * @mid: frequency offset, center of the four tones, Hz
 * @dev: deviation of the outer tones from @mid, Hz
 */
struct match {
	float fit;
	double at;
	const struct sync_word *sync;
	bool voice;
	float mid;
	float dev;
};

/**
 * struct call - voice call
 * @on: call in progress
 * @from: source ID
 * @to: destination ID, group or radio
 * @group: @to is a group
 * @start: sample index of the start
 * @alias: talker alias, as received so far
 * @alias_parts: bitmask of the received alias blocks
 * @named: talker alias was logged
 * @placed: position was logged
 */
struct call {
	bool on;
	int from;
	int to;
	bool group;
	double start;
	uint8_t alias[28];
	int alias_parts;
	bool named;
	bool placed;
};

/**
 * struct slot - state of one TDMA slot
 * @used: slot is active
 * @last: sample index of the sync position of the last burst
 * @sync: last sync word
 * @color: color code, -1: unknown
 * @number: 1 or 2, 0: unknown
 * @secret: voice is encrypted
 * @voice: remaining bursts of the superframe, which have no sync word
 * @embedded: embedded LC, 4 fragments of 32 bits
 * @pieces: number of fragments received
 * @call: voice call
 * @data: data packet
 * @control: last CSBK, used to drop repetitions
 */
struct slot {
	bool used;
	double last;
	struct match sync;
	int color;
	int number;
	bool secret;
	int voice;
	uint8_t embedded[128];
	int pieces;
	struct call call;
	struct dmr_data data;
	uint8_t control[12];
};

static struct channel channel = { .half = 5500 };
static struct slot slots[2];
static struct match best;
static double khz; /* tuned frequency */

/* Instantaneous frequency in Hz, before and after the matched filter. */
static float raw[RING];
static float level[RING];
/* Sample counter. Starts at RING to keep all indices positive. */
static long now = RING;
static long looked = RING; /* sync search position */

/* Discard all state, required after retuning. */
void dmr_reset(void)
{
	voice_end(&slots[0]);
	voice_end(&slots[1]);
	memset(slots, 0, sizeof(slots));
	best.fit = 0;
	looked = now;
}

/*
 * Symbols
 */

#define MATCHED_HALF 83 /* samples, 4 symbols */
#define MATCHED_TAPS (2 * MATCHED_HALF + 1)

/**
 * dmr_pulse() - impulse response of the symbol filter
 * @t: time from the center, symbols
 *
 * Root raised cosine with a roll-off of 0.2, as specified. The cascade of the
 * transmit and the receive filter has no intersymbol interference.
 */
double dmr_pulse(double t)
{
	const double roll = .2, x = 4 * roll * t;

	if (fabs(t) < .000001)
		return 1 - roll + 4 * roll / M_PI;
	if (fabs(fabs(x) - 1) < .000001)
		return roll / sqrt(2) *
		       ((1 + 2 / M_PI) * sin(M_PI / 4 / roll) +
			(1 - 2 / M_PI) * cos(M_PI / 4 / roll));
	return (sin(M_PI * t * (1 - roll)) + x * cos(M_PI * t * (1 + roll))) /
	       (M_PI * t * (1 - x * x));
}

static float matched_filter(long at)
{
	static float h[MATCHED_TAPS];
	float sum = 0;
	int i;

	if (!h[MATCHED_HALF]) {
		for (i = 0; i < MATCHED_TAPS; i++)
			sum += dmr_pulse((i - MATCHED_HALF) / CLOCK);
		for (i = 0; i < MATCHED_TAPS; i++)
			h[i] = dmr_pulse((i - MATCHED_HALF) / CLOCK) / sum;
		sum = 0;
	}
	for (i = 0; i < MATCHED_TAPS; i++)
		sum += h[i] * raw[(at - i + RING) % RING];
	return sum;
}

/* Frequency at the fractional sample index @t, linear interpolation. */
static float level_at(double t)
{
	const long i = floor(t);
	const float part = t - i;

	return level[i % RING] * (1 - part) + level[(i + 1) % RING] * part;
}

/* Symbol @n of the burst with its sync word at @at, nominally -3 to 3. */
static float symbol(const struct match *m, double at, int n)
{
	const float f = level_at(at + (n - SYNC_AT) * CLOCK);

	return clamp((f - m->mid) / m->dev * 3, -4, 4);
}

/* Dibits: 01 is +3, 00 is +1, 10 is -1, 11 is -3. */
static void symbol_bits(float s, uint8_t *bit)
{
	bit[0] = s < 0;
	bit[1] = fabsf(s) > 2;
}

/**
 * try_sync() - correlate with all sync words
 * @at: sample index of the first sync symbol
 *
 * Uses one sample per symbol. Offset and deviation are estimated by a linear
 * fit.
 *
 * Return: match with the highest correlation, @fit is 0 if the deviation is
 * out of range.
 */
static struct match try_sync(long at)
{
	struct match m = { .at = at };
	float v[SYNC_SYMBOLS], sum = 0, square = 0, dot, fit, spread;
	unsigned int k;
	int i, ones;
	bool high;

	for (i = 0; i < SYNC_SYMBOLS; i++) {
		v[i] = level[(at + (int)(i * CLOCK + .5)) % RING];
		sum += v[i];
		square += v[i] * v[i];
	}
	spread = square - sum * sum / SYNC_SYMBOLS;
	if (spread < 1)
		return m;

	for (k = 0; k < ARRAY_SIZE(sync_words); k++) {
		dot = 0;
		ones = 0;
		for (i = 0; i < SYNC_SYMBOLS; i++) {
			/* +3 is 01, -3 is 11. */
			high = !(sync_words[k].word >> (47 - 2 * i) & 1);
			ones += high ? 1 : -1;
			dot += high ? v[i] : -v[i];
		}
		dot -= sum * ones / SYNC_SYMBOLS;
		fit = SYNC_SYMBOLS - (float)ones * ones / SYNC_SYMBOLS;
		if (fabsf(dot) / sqrtf(fit * spread) <= m.fit)
			continue;
		m.fit = fabsf(dot) / sqrtf(fit * spread);
		m.sync = &sync_words[k];
		m.voice = dot < 0;
		m.dev = fabsf(dot) / fit;
		m.mid = (sum - dot / fit * ones) / SYNC_SYMBOLS;
	}
	if (m.dev < DEV_MIN || m.dev > DEV_MAX)
		m.fit = 0;
	return m;
}

/*
 * Packet log
 */

/* Fill in the fields common to all entries. */
static struct packet_entry new_entry(const struct slot *s)
{
	struct packet_entry p = {
		.at = unix_time(),
		.khz = khz + s->sync.mid / 1e3,
		.kind = "DMR",
		.baud = 2 * BAUD,
		.dev = lrintf(s->sync.dev),
		.crc = CRC_RIGHT,
	};
	struct text info = { .buf = p.info, .size = sizeof(p.info) };

	if (s->color >= 0)
		text_add(&info, "color code %d", s->color);
	else
		text_add(&info, "color code ?");
	if (s->number)
		text_add(&info, ", slot %d", s->number);
	return p;
}

static void add_info(struct packet_entry *p, const char *what,
		     const struct call *call)
{
	struct text info = {
		.buf = p->info,
		.size = sizeof(p->info),
		.len = strlen(p->info),
	};

	text_add(&info, ", %s %d to %s%d", what, call->from,
		 call->group ? "group " : "", call->to);
}

static void end_call(struct slot *s)
{
	struct packet_entry p;
	char text[40];
	int n;

	voice_end(s);
	if (!s->call.on)
		return;
	s->call.on = false;
	p = new_entry(s);
	add_info(&p, "call", &s->call);
	n = snprintf(text, sizeof(text), "Voice call end, %.1f s",
		     (s->last - s->call.start) / FS);
	packet_set_text(&p, (uint8_t *)text, n);
	packet_log_add(&p);
}

static void start_call(struct slot *s, const uint8_t *lc)
{
	struct call call = {
		.on = true,
		.to = lc[3] << 16 | lc[4] << 8 | lc[5],
		.from = lc[6] << 16 | lc[7] << 8 | lc[8],
		.group = (lc[0] & 63) == LC_GROUP,
	};
	struct packet_entry p;
	const char *text = "Voice call start";

	if (s->call.on && s->call.from == call.from && s->call.to == call.to)
		return;
	end_call(s);
	p = new_entry(s);
	call.start = s->last;
	s->secret = lc[2] & 0x40;
	s->call = call;
	add_info(&p, "call", &call);
	if (lc[2] & 0x80)
		text = "Voice call start, EMERGENCY";
	else if (lc[2] & 0x40)
		text = "Voice call start, encrypted";
	packet_set_text(&p, (const uint8_t *)text, strlen(text));
	packet_set_data(&p, lc, 9);
	packet_log_add(&p);
}

/*
 * Link control
 */

/* Talker alias: header and up to three blocks, 7 bytes each. */
static void read_alias(struct slot *s, const uint8_t *lc)
{
	const int part = (lc[0] & 63) - LC_ALIAS;
	struct call *call = &s->call;
	const uint8_t *a = call->alias;
	struct packet_entry p;
	uint8_t bit[8 * sizeof(call->alias)], text[32];
	int format, len, have, need, i;

	if (!call->on || call->named)
		return;
	memcpy(call->alias + 7 * part, lc + 2, 7);
	call->alias_parts |= 1 << part;

	/* Byte 0: format in bits 7-6, length in bits 5-1. */
	format = a[0] >> 6;
	len = a[0] >> 1 & 31;
	for (have = 0; call->alias_parts >> have & 1; have++)
		;
	if (format == 0)
		need = (7 * len + 14) / 8;
	else
		need = 1 + (format == 3 ? 2 * len : len);
	if (need > (int)sizeof(call->alias))
		need = sizeof(call->alias);
	if (!len || 7 * have < need)
		return;

	p = new_entry(s);
	add_info(&p, "call", call);
	if (format == 3) {
		packet_set_utf16(&p, a + 1, len < 13 ? len : 13, false);
	} else if (format) {
		packet_set_text(&p, a + 1, len < 27 ? len : 27);
	} else {
		/* 7-bit characters start at bit 0 of byte 0. */
		for (i = 0; i < (int)sizeof(call->alias); i++)
			bits_put(bit + 8 * i, a[i], 8);
		for (i = 0; i < len; i++)
			text[i] = bits_get(bit + 7 + 7 * i, 7);
		packet_set_text(&p, text, len);
	}
	packet_log_add(&p);
	call->named = true;
}

/*
 * GPS info LC. Two's complement, longitude with 25 bits for 360 degrees,
 * latitude with 24 bits for 180 degrees.
 */
static void read_gps(struct slot *s, const uint8_t *lc)
{
	const uint32_t east = (uint32_t)lc[2] << 24 | lc[3] << 16 | lc[4] << 8 |
			      lc[5];
	const uint32_t north = (uint32_t)lc[6] << 24 | lc[7] << 16 | lc[8] << 8;
	struct packet_entry p;

	if (!s->call.on || s->call.placed)
		return;
	p = new_entry(s);
	add_info(&p, "embedded position,", &s->call);
	p.has_place = true;
	p.lon = (int32_t)(east << 7) / 4294967296. * 360;
	p.lat = (int32_t)north / 4294967296. * 180;
	packet_set_data(&p, lc, 9);
	packet_log_add(&p);
	s->call.placed = true;
}

/*
 * @lc: byte 0: opcode, byte 1: feature set ID. With an ID other than 0, the
 * manufacturer defines the content. Calls are an exception: some radios set the
 * ID of their manufacturer in calls that follow the standard.
 */
static void take_lc(struct slot *s, const uint8_t *lc)
{
	const int kind = lc[0] & 63;

	if (kind == LC_GROUP || kind == LC_PRIVATE)
		start_call(s, lc);
	else if (lc[1])
		return;
	else if (kind >= LC_ALIAS && kind <= LC_ALIAS_END)
		read_alias(s, lc);
	else if (kind == LC_GPS)
		read_gps(s, lc);
}

/*
 * Bursts
 */

static void read_control(struct slot *s, const uint8_t *b)
{
	const int kind = b[0] & 63;
	struct packet_entry p;
	struct text info;

	/* Preamble CSBKs carry no information. */
	if (kind == 0x3d || !memcmp(b, s->control, sizeof(s->control)))
		return;
	memcpy(s->control, b, sizeof(s->control));
	p = new_entry(s);
	info = (struct text){
		.buf = p.info,
		.size = sizeof(p.info),
		.len = strlen(p.info),
	};
	if (b[1])
		/* The content is not defined by the standard. */
		text_add(&info, ", control message %d of manufacturer %d", kind,
			 b[1]);
	else
		text_add(&info, ", control message %d, %d to %d", kind,
			 b[7] << 16 | b[8] << 8 | b[9],
			 b[4] << 16 | b[5] << 8 | b[6]);
	packet_set_data(&p, b, 12);
	packet_log_add(&p);
}

/* Unified single block data. Only service type 0 (LIP) is decoded. */
static void read_single(struct slot *s, const uint8_t *b)
{
	struct packet_entry p = new_entry(s);

	if (b[0] >> 4)
		return;
	dmr_lip(&p, b, 10, 6);
	packet_set_data(&p, b, 12);
	packet_log_add(&p);
}

/* Verify the CRC-CCITT in the last two bytes. @mask: CRC mask of the type. */
static bool block_ok(const uint8_t *b, uint16_t mask)
{
	return (dmr_crc16(b, 10) ^ mask) == (b[10] << 8 | b[11]);
}

/* Read the 98 information symbols, which surround the slot type and sync. */
static void read_info(const struct slot *s, double at, float *out)
{
	const int half = DMR_POINTS;
	int i;

	for (i = 0; i < half; i++) {
		out[i] = symbol(&s->sync, at, i);
		out[half + i] = symbol(&s->sync, at, BURST_SYMBOLS - half + i);
	}
}

static void take_data_burst(struct slot *s, double at)
{
	float sym[2 * DMR_POINTS];
	uint8_t info[DMR_INFO], around[20], b[DMR_BLOCK_MAX];
	struct packet_entry entry;
	int i, type;
	bool ok;

	/* The slot type surrounds the sync word: 10 bits on each side. */
	for (i = 0; i < 5; i++) {
		symbol_bits(symbol(&s->sync, at, SYNC_AT - 5 + i),
			    around + 2 * i);
		symbol_bits(symbol(&s->sync, at, SYNC_AT + SYNC_SYMBOLS + i),
			    around + 10 + 2 * i);
	}
	type = dmr_slot_type(around);
	if (type < 0)
		return;
	s->color = type >> 4;
	type &= 15;

	read_info(s, at, sym);
	for (i = 0; i < 2 * DMR_POINTS; i++)
		symbol_bits(sym[i], info + 2 * i);

	if (type == DMR_RATE_34) {
		dmr_data_block(&s->data, type, b, dmr_trellis(sym, b) < 60);
		return;
	}
	if (type == DMR_RATE_1) {
		/* Uncoded, the 4 bits in the center are not used. */
		for (i = 0; i < 24; i++)
			b[i] = bits_get(info + 8 * i + (i < 12 ? 0 : 4), 8);
		dmr_data_block(&s->data, type, b, true);
		return;
	}

	ok = dmr_bptc(info, b);
	switch (type) {
	case DMR_LC_HEADER:
		if (dmr_lc_ok(b, 0x96))
			take_lc(s, b);
		break;
	case DMR_TERMINATOR:
		if (dmr_lc_ok(b, 0x99))
			end_call(s);
		break;
	case DMR_CSBK:
		if (block_ok(b, 0xa5a5))
			read_control(s, b);
		break;
	case DMR_DATA_HEADER:
		if (block_ok(b, 0xcccc)) {
			entry = new_entry(s);
			dmr_data_header(&s->data, b, &entry);
		}
		break;
	case DMR_SINGLE_BLOCK:
		if (block_ok(b, 0x3333))
			read_single(s, b);
		break;
	case DMR_RATE_12:
		dmr_data_block(&s->data, type, b, ok);
		break;
	}
}

/* The voice frames are split around the sync or EMB field. */
static void take_voice(struct slot *s, double at)
{
	uint8_t bit[VOICE_BITS];
	int i, n;

	if (s->secret)
		return;
	for (i = 0; i < VOICE_BITS / 2; i++) {
		n = i < SYNC_AT ? i : i + SYNC_SYMBOLS;
		symbol_bits(symbol(&s->sync, at, n), bit + 2 * i);
	}
	voice_burst(s, bit);
}

/* Voice burst without a sync word: EMB field and embedded LC fragment. */
static void take_embedded(struct slot *s, double at)
{
	uint8_t mid[48], emb[16], lc[9];
	int i, v;

	for (i = 0; i < SYNC_SYMBOLS; i++)
		symbol_bits(symbol(&s->sync, at, SYNC_AT + i), mid + 2 * i);
	memcpy(emb, mid, 8);
	memcpy(emb + 8, mid + 40, 8);
	v = dmr_emb(emb);
	if (v < 0) {
		s->pieces = 0;
		return;
	}
	s->color = v >> 3;
	s->secret = v & 4;
	take_voice(s, at);

	/* LCSS: 1: first fragment, 3: continuation, 2: last fragment */
	v &= 3;
	if (v == 1)
		s->pieces = 0;
	else if (!v || !s->pieces)
		return;
	memcpy(s->embedded + 32 * s->pieces, mid + 8, 32);
	s->pieces = (s->pieces + 1) % 4;
	if (v != 2) {
		return;
	} else if (s->pieces) {
		s->pieces = 0;
		return;
	}
	if (dmr_embedded_lc(s->embedded, lc))
		take_lc(s, lc);
}

/* Decode the TACT in the CACH of a repeater. Return: slot, 0 if invalid. */
static int read_cach(const struct match *m)
{
	uint8_t bit[2 * CACH_SYMBOLS];
	bool access, slot, start, stop;
	int i;

	for (i = 0; i < CACH_SYMBOLS; i++)
		symbol_bits(symbol(m, m->at, i - CACH_SYMBOLS), bit + 2 * i);
	access = bit[0];
	slot = bit[4];
	start = bit[8];
	stop = bit[12];
	if ((access ^ slot ^ start) != bit[14] ||
	    (slot ^ start ^ stop) != bit[18] ||
	    (access ^ slot ^ stop) != bit[22])
		return 0;
	return slot + 1;
}

/*
 * Assign a burst to a slot by its timing modulo 60 ms, tolerance 6 ms. If none
 * matches, the slot that has been inactive for longest is reused.
 */
static struct slot *slot_at(double at)
{
	struct slot *s, *old = &slots[0];
	double off;

	for (s = slots; s < slots + ARRAY_SIZE(slots); s++) {
		off = remainder(at - s->last, FRAME_SAMPLES);
		if (s->used && fabs(off) < 600)
			return s;
		if (!s->used || (old->used && s->last < old->last))
			old = s;
	}
	dmr_data_end(&old->data);
	end_call(old);
	*old = (struct slot){ .used = true, .color = -1 };
	return old;
}

static void take_burst(const struct match *m)
{
	struct slot *s = slot_at(m->at);
	const int number = m->sync->repeater ? read_cach(m) : m->sync->slot;

	s->last = m->at;
	s->sync = *m;
	if (number)
		s->number = number;
	s->pieces = 0;
	s->voice = m->voice ? SUPERFRAME - 1 : 0;
	if (m->voice)
		take_voice(s, m->at);
	else
		take_data_burst(s, m->at);
}

/* Search for a sync word, use the maximum correlation within half a symbol. */
static void search(long at)
{
	const struct match m = try_sync(at);

	if (m.fit > FIT_MIN && m.fit > best.fit)
		best = m;
	if (best.fit && at > best.at + CLOCK / 2) {
		take_burst(&best);
		best.fit = 0;
	}
}

/* Process bursts without a sync word, release the slot after a timeout. */
static void follow_slot(struct slot *s, long at)
{
	if (!s->used)
		return;
	if (s->voice && at > s->last + FRAME_SAMPLES + CLOCK) {
		s->last += FRAME_SAMPLES;
		s->voice--;
		take_embedded(s, s->last);
	}
	if (at > s->last + QUIET) {
		dmr_data_end(&s->data);
		end_call(s);
		s->used = false;
	}
}

/**
 * dmr_feed() - process I/Q samples
 * @iq: samples, 100 kS/s
 * @n: number of samples
 * @middle: center frequency of @iq, kHz
 * @dial: tuned frequency, kHz
 */
void dmr_feed(const int16_t iq[][2], int n, double middle, double dial)
{
	float complex y;
	unsigned int k;
	int i;

	khz = dial;
	for (i = 0; i < n; i++, now++) {
		y = iq[i][0] + I * iq[i][1];
		raw[now % RING] = channel_sample(&channel, y, dial - middle);
		level[now % RING] = matched_filter(now);
	}
	for (; looked + LAG < now; looked++) {
		search(looked);
		for (k = 0; k < ARRAY_SIZE(slots); k++)
			follow_slot(&slots[k], looked);
	}
}
