// SPDX-License-Identifier: GPL-3.0-only
/*
 * Mode S and ADS-B decoder for 1090 MHz.
 *
 * The board detects the Mode S preamble and transfers the power of the samples
 * after it, two values per microsecond (struct piece in pulses.h). This file
 * demodulates the PPM bits, checks and parses the messages, and maintains a
 * list of aircraft.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "adsb.h"
#include "firmware/main/pulses.h"

#define PLANES 200
#define LOG 12 /* messages */
#define LONG_BITS 112 /* extended squitter */
#define LONG_BYTES 14
#define SHORT_BYTES 7

/**
 * struct plane - one aircraft
 * @icao: 24-bit ICAO address
 * @n: number of messages received
 * @seen: time of the last message, seconds
 * @at: time of the last even and the last odd position message, seconds
 * @placed: time of the last decoded position, seconds
 * @call: callsign
 * @squawk: Mode A code, 4 octal digits
 * @alt: barometric altitude, feet
 * @kt: speed, knots
 * @track: track or heading, degrees
 * @climb: vertical rate, feet per minute
 * @has_alt: @alt is valid
 * @has_speed: @kt and @track are valid
 * @has_climb: @climb is valid
 * @has_pos: @lat and @lon are valid
 * @ground: on the ground
 * @cpr: CPR latitude and longitude as a fraction of a zone, for even and odd
 * @lat: latitude, degrees
 * @lon: longitude, degrees
 */
struct plane {
	uint32_t icao;
	unsigned int n;
	double seen;
	double at[2];
	double placed;
	char call[9];
	char squawk[5];
	int alt;
	int kt;
	int track;
	int climb;
	bool has_alt;
	bool has_speed;
	bool has_climb;
	bool has_pos;
	bool ground;
	double cpr[2][2];
	double lat;
	double lon;
};

struct log_line {
	double at;
	char hex[2 * LONG_BYTES + 1];
	char text[90];
};

/**
 * struct adsb - decoder state
 * @list: aircraft
 * @messages: number of valid messages
 * @pieces: number of pieces received from the board
 * @wave: power values of the piece shown in the UI
 * @wave_good: @wave contained a valid message
 * @wave_at: time of @wave, seconds
 * @level: power of the preamble pulses of @wave
 * @noise: noise power
 * @log: ring buffer of the last messages
 * @nlog: number of messages ever written to @log
 */
struct adsb {
	struct plane list[PLANES];
	unsigned int messages;
	unsigned int pieces;
	uint8_t wave[PIECE];
	bool wave_good;
	double wave_at;
	uint32_t level;
	uint32_t noise;
	struct log_line log[LOG];
	unsigned int nlog;
};

struct adsb_status adsb_status;
const size_t adsb_piece_size = sizeof(struct piece);

static struct adsb air;

/*
 * Messages
 */

/* @first: bit number, starting at 1 as in the standards. */
static uint32_t get_bits(const uint8_t *m, int first, int n)
{
	uint32_t v = 0;
	int i;

	for (i = first - 1; i < first - 1 + n; i++)
		v = v << 1 | (m[i / 8] >> (7 - i % 8) & 1);
	return v;
}

/**
 * checksum() - compute the Mode S parity syndrome
 * @m: the message
 * @bytes: its length
 *
 * Return: 0 for a valid message without overlay. Some formats overlay the
 * parity with the ICAO address or the interrogator code, which is returned.
 */
static uint32_t checksum(const uint8_t *m, int bytes)
{
	uint32_t c = 0;
	int i, b;

	for (i = 0; i < bytes - 3; i++) {
		c ^= (uint32_t)m[i] << 16;
		for (b = 0; b < 8; b++)
			c = c & 0x800000 ? c << 1 ^ 0xfff409 : c << 1;
		c &= 0xffffff;
	}
	return c ^ get_bits(m, bytes * 8 - 23, 24);
}

/**
 * find_plane() - look up an aircraft
 * @icao: ICAO address
 * @now: time, seconds
 * @add: add it if missing, replacing the least recently received entry
 *
 * Entries older than 300 s are not matched.
 *
 * Return: the aircraft, or NULL.
 */
static struct plane *find_plane(uint32_t icao, double now, bool add)
{
	struct plane *old = &air.list[0];
	struct plane *p;

	for (p = air.list; p < air.list + PLANES; p++) {
		if (p->n && p->icao == icao && now - p->seen < 300)
			return p;
		if (!p->n || (old->n && p->seen < old->seen))
			old = p;
	}
	if (!add)
		return NULL;

	*old = (struct plane){
		.icao = icao,
		.seen = now,
		.at = { -99, -99 },
		.placed = -999,
	};
	return old;
}

/* Floored modulo. The result is not negative for @b > 0. */
static double modulo(double a, double b)
{
	return a - b * floor(a / b);
}

/* Normalize to -180 to 180 degrees. */
static double wrap_lon(double lon)
{
	return modulo(lon + 180, 360) - 180;
}

/* Number of CPR longitude zones (NL) at a latitude. */
static int lon_zones(double lat)
{
	double c;

	lat = fabs(lat);
	if (lat < .000000001)
		return 59;
	if (lat >= 87)
		return lat > 87 ? 1 : 2;
	c = cos(M_PI / 180 * lat);
	return (int)floor(2 * M_PI / acos(1 - (1 - cos(M_PI / 30)) / (c * c)));
}

/* Position with fraction @part of a zone that is closest to @last. */
static double nearest(double last, double zone, double part)
{
	return zone * (floor(last / zone) +
		       floor(.5 + modulo(last, zone) / zone - part) + part);
}

static void place_near_last(struct plane *p, int odd)
{
	int zones;

	p->lat = nearest(p->lat, 360. / (60 - odd), p->cpr[odd][0]);
	zones = lon_zones(p->lat) - odd;
	p->lon = wrap_lon(nearest(p->lon, 360. / (zones > 0 ? zones : 1),
				  p->cpr[odd][1]));
}

/* Globally unambiguous CPR decoding from an even and an odd position. */
static bool place_from_two(struct plane *p, int odd)
{
	const double *even = p->cpr[0];
	const double *other = p->cpr[1];
	double j, m, lat[2];
	int i, zones, n;

	if (fabs(p->at[0] - p->at[1]) > 10)
		return false;

	j = floor(59 * even[0] - 60 * other[0] + .5);
	lat[0] = 6 * (modulo(j, 60) + even[0]);
	lat[1] = 360. / 59 * (modulo(j, 59) + other[0]);
	for (i = 0; i < 2; i++) {
		if (lat[i] >= 270)
			lat[i] -= 360;
	}
	zones = lon_zones(lat[0]);
	if (zones != lon_zones(lat[1]) || fabs(lat[0]) > 90 ||
	    fabs(lat[1]) > 90)
		return false;

	n = zones - odd > 0 ? zones - odd : 1;
	m = floor(even[1] * (zones - 1) - other[1] * zones + .5);
	p->lat = lat[odd];
	p->lon = wrap_lon(360. / n * (modulo(m, n) + p->cpr[odd][1]));
	return true;
}

/**
 * place_plane() - decode the position of an aircraft
 * @p: the aircraft
 * @odd: format of the last position message, 0: even, 1: odd
 * @now: time, seconds
 *
 * A message contains only the position within a CPR zone. The zone is derived
 * from a decoded position less than 60 s old, or from an even and an odd
 * message at most 10 s apart.
 *
 * Return: true if @p has a new position.
 */
static bool place_plane(struct plane *p, int odd, double now)
{
	if (now - p->placed < 60)
		place_near_last(p, odd);
	else if (!place_from_two(p, odd))
		return false;
	p->placed = now;
	p->has_pos = true;
	return true;
}

/* Octal digit from a 13-bit field, given the positions of its bits. */
static unsigned int squawk_digit(uint32_t v, int one, int two, int four)
{
	return (v >> (12 - one) & 1) | (v >> (12 - two) & 1) << 1 |
	       (v >> (12 - four) & 1) << 2;
}

/* @v: C1 A1 C2 A2 C4 A4 X B1 D1 B2 D2 B4 D4, the digits are A B C D. */
static void read_squawk(struct plane *p, uint32_t v, struct text *t)
{
	snprintf(p->squawk, sizeof(p->squawk), "%u%u%u%u",
		 squawk_digit(v, 1, 3, 5), squawk_digit(v, 7, 9, 11),
		 squawk_digit(v, 0, 2, 4), squawk_digit(v, 8, 10, 12));
	text_add(t, "squawk %s", p->squawk);
}

/* Only the encoding with M = 0 and Q = 1 is supported: steps of 25 ft. */
static void read_altitude(struct plane *p, uint32_t v, struct text *t)
{
	if ((v & 0x50) != 0x10) {
		text_add(t, "altitude not decoded");
		return;
	}
	v = (v >> 2 & 0x7e0) | (v >> 1 & 0x10) | (v & 15);
	p->alt = (int)v * 25 - 1000;
	p->has_alt = true;
	text_add(t, "%d ft", p->alt);
}

static void read_call(struct plane *p, const uint8_t *m, struct text *t)
{
	int i, c;

	for (i = 0; i < 8; i++) {
		c = get_bits(m, 41 + 6 * i, 6);
		if (c >= 1 && c <= 26)
			p->call[i] = 'A' + c - 1;
		else if (c >= 48 && c <= 57)
			p->call[i] = '0' + c - 48;
		else
			p->call[i] = ' ';
	}
	for (i = 7; i >= 0 && p->call[i] == ' '; i--)
		p->call[i] = 0;
	text_add(t, "callsign %s", p->call);
}

static void read_position(struct plane *p, const uint8_t *m, int type,
			  double now, struct text *t)
{
	const uint32_t v = get_bits(m, 41, 12);
	const int odd = get_bits(m, 54, 1);

	p->ground = false;
	/* Type codes 20 to 22 contain the GNSS height, which is not used. */
	if (type <= 18 && v & 16) {
		p->alt = (int)((v >> 1 & 0x7f0) | (v & 15)) * 25 - 1000;
		p->has_alt = true;
		text_add(t, "%d ft, ", p->alt);
	}
	p->cpr[odd][0] = get_bits(m, 55, 17) / 131072.;
	p->cpr[odd][1] = get_bits(m, 72, 17) / 131072.;
	p->at[odd] = now;
	if (place_plane(p, odd, now))
		text_add(t, "position %.4f, %.4f", p->lat, p->lon);
	else
		text_add(t, "position incomplete");
}

/* @sub: 1, 2: ground speed, 3, 4: airspeed. 2, 4: supersonic, steps of 4 kt. */
static void read_speed(struct plane *p, const uint8_t *m, int sub,
		       struct text *t)
{
	const int step = sub % 2 ? 1 : 4;
	const int x = get_bits(m, 47, 10);
	const int y = get_bits(m, 58, 10);
	const int climb = get_bits(m, 70, 9);
	double east, north;
	bool known = true;

	if (sub <= 2 && x && y) {
		east = (x - 1) * step * (get_bits(m, 46, 1) ? -1 : 1);
		north = (y - 1) * step * (get_bits(m, 57, 1) ? -1 : 1);
		p->kt = lrint(hypot(east, north));
		p->track = (int)lrint(modulo(atan2(east, north) * 180 / M_PI,
					     360)) %
			   360;
		p->has_speed = true;
	} else if (sub > 2 && y && get_bits(m, 46, 1)) {
		p->kt = (y - 1) * step;
		p->track = x * 360 / 1024;
		p->has_speed = true;
	} else {
		known = false;
	}
	if (known)
		text_add(t, "%d kt, track %d", p->kt, p->track);
	else
		text_add(t, "speed not available");
	if (climb) {
		p->climb = (climb - 1) * 64 * (get_bits(m, 69, 1) ? -1 : 1);
		p->has_climb = true;
		text_add(t, ", vertical rate %d ft/min", p->climb);
	}
}

/* Extended squitter, DF17 and DF18. */
static void read_adsb(struct plane *p, const uint8_t *m, double now,
		      struct text *t)
{
	const int type = get_bits(m, 33, 5);
	const int sub = get_bits(m, 38, 3);

	if (type >= 1 && type <= 4) {
		read_call(p, m, t);
	} else if (type >= 5 && type <= 8) {
		p->ground = true;
		text_add(t, "on the ground");
	} else if ((type >= 9 && type <= 18) || (type >= 20 && type <= 22)) {
		read_position(p, m, type, now, t);
	} else if (type == 19 && sub >= 1 && sub <= 4) {
		read_speed(p, m, sub, t);
	} else if (type == 28 && sub == 1) {
		read_squawk(p, get_bits(m, 44, 13), t);
	} else {
		text_add(t, "type %d", type);
	}
}

/**
 * plane_of_message() - validate a message and identify the aircraft
 * @m: the message
 * @bytes: its length
 * @now: time, seconds
 *
 * Return: the aircraft, or NULL if the message cannot be validated.
 */
static struct plane *plane_of_message(const uint8_t *m, int bytes, double now)
{
	const uint32_t check = checksum(m, bytes);
	const uint32_t icao = get_bits(m, 9, 24);
	struct plane *p;

	switch (m[0] >> 3) {
	case 17:
	case 18:
		/* DF18: only control field 0 is ADS-B with an ICAO address. */
		if (check || !icao || (m[0] >> 3 == 18 && m[0] & 7))
			return NULL;
		return find_plane(icao, now, true);
	case 11:
		/* Values up to 79 are the interrogator code (II or SI). */
		if (check >= 80 || !icao)
			return NULL;
		return find_plane(icao, now, !check);
	case 0:
	case 4:
	case 5:
	case 16:
	case 20:
	case 21:
		/*
		 * The parity is overlaid with the address. The only possible
		 * check is that the address is known.
		 */
		p = find_plane(check, now, false);
		return p && p->n >= 2 ? p : NULL;
	default:
		return NULL;
	}
}

static void log_message(const struct plane *p, const uint8_t *m, int bytes,
			const char *text)
{
	struct log_line *l = &air.log[air.nlog++ % LOG];
	int i;

	l->at = p->seen;
	for (i = 0; i < bytes; i++)
		snprintf(l->hex + 2 * i, 3, "%02X", m[i]);
	snprintf(l->text, sizeof(l->text), "%06X %s", p->icao, text);
}

/* Return: false if the message cannot be validated. */
static bool read_message(const uint8_t *m, int bytes, double now)
{
	struct plane *p = plane_of_message(m, bytes, now);
	char buf[80];
	struct text t = { .buf = buf, .size = sizeof(buf) };

	if (!p)
		return false;
	p->n++;
	p->seen = now;
	air.messages++;

	switch (m[0] >> 3) {
	case 17:
	case 18:
		read_adsb(p, m, now, &t);
		break;
	case 5:
	case 21:
		read_squawk(p, get_bits(m, 20, 13), &t);
		break;
	case 11:
		text_add(&t, "all-call reply");
		break;
	default:
		read_altitude(p, get_bits(m, 20, 13), &t);
		break;
	}
	log_message(p, m, bytes, buf);
	return true;
}

/*
 * Demodulation
 */

/**
 * struct trellis - state of the Viterbi search
 * @cost: accumulated squared error. Index: pulse in the second half of the bit
 * @from: for each bit and state, the preceding state
 */
struct trellis {
	float cost[2];
	uint8_t from[LONG_BITS][2];
};

/**
 * find_bits() - maximum likelihood sequence estimation of the PPM bits
 * @p: amplitude, two values per bit, 1.0 is the level of the preamble
 * @late: fraction of each pulse that falls into the next value
 * @full: amplitude of a pulse aligned to the values
 * @tr: the result
 *
 * Each bit has a pulse in exactly one of its halves. The only intersymbol
 * interference is from a pulse in the second half of the preceding bit, hence
 * two states.
 */
static void find_bits(const float *p, float late, float full,
		      struct trellis *tr)
{
	float next[2], best, a, b, cost;
	int i, bit, on;

	tr->cost[0] = 0;
	tr->cost[1] = 1e9f;
	for (i = 0; i < LONG_BITS; i++, p += 2) {
		/* Bit 1: pulse in the first half. Bit 0: in the second half. */
		for (bit = 0; bit < 2; bit++) {
			best = 1e18f;
			for (on = 0; on < 2; on++) {
				a = p[0] -
				    full * ((1 - late) * bit + late * on);
				b = p[1] -
				    full * ((1 - late) * !bit + late * bit);
				cost = tr->cost[on] + a * a + b * b;
				if (cost < best) {
					best = cost;
					tr->from[i][!bit] = on;
				}
			}
			next[!bit] = best;
		}
		tr->cost[0] = next[0];
		tr->cost[1] = next[1];
	}
}

/*
 * Invert the 5 least reliable bits, one at a time, until the message is valid.
 */
static bool repair(uint8_t *m, float *sure, double now)
{
	int tries, i, w;
	bool good;

	for (tries = 0; tries < 5; tries++) {
		w = 5; /* the downlink format, bits 0 to 4, is kept */
		for (i = 5; i < LONG_BITS; i++) {
			if (sure[i] < sure[w])
				w = i;
		}
		sure[w] = 999;
		m[w / 8] ^= 128 >> w % 8;
		good = read_message(m, LONG_BYTES, now);
		m[w / 8] ^= 128 >> w % 8;
		if (good)
			return true;
	}
	return false;
}

/* Trace back through the trellis, assemble the bytes and parse them. */
static bool trace_back(const float *p, const struct trellis *tr, int bytes,
		       double now)
{
	uint8_t m[LONG_BYTES] = { 0 };
	float sure[LONG_BITS];
	bool on;
	int i;

	/*
	 * Only noise follows a short message. Its final state is derived from
	 * the last bit alone.
	 */
	if (bytes == LONG_BYTES)
		on = tr->cost[1] < tr->cost[0];
	else
		on = p[LONG_BITS - 1] > p[LONG_BITS - 2];
	for (i = bytes * 8 - 1; i >= 0; i--) {
		if (!on)
			m[i / 8] |= 128 >> i % 8;
		sure[i] = fabsf(p[2 * i] - p[2 * i + 1]);
		on = tr->from[i][on];
	}

	/* The first bit defines the length. */
	if (m[0] >> 7 ? bytes != LONG_BYTES : bytes == LONG_BYTES)
		return false;
	if (read_message(m, bytes, now))
		return true;
	if (m[0] >> 3 != 17 && m[0] >> 3 != 18)
		return false;
	return repair(m, sure, now);
}

/**
 * read_piece() - demodulate and parse one piece
 * @f: the piece
 * @now: time, seconds
 *
 * The pulses are not aligned to the samples, a part of each falls into the
 * next value. Several fractions are tried until a message is valid.
 *
 * Return: true if the piece contains a valid message.
 */
static bool read_piece(const struct piece *f, double now)
{
	static const float parts[] = { 0, .15, .3, .45, .95, .8, .65, .55 };
	const float *p;
	struct trellis tr;
	float v[PIECE], late, full;
	bool early;
	unsigned int k;
	int i;

	for (i = 0; i < PIECE; i++)
		v[i] = sqrtf(f->p[i] / 64.f);

	for (k = 0; k < ARRAY_SIZE(parts); k++) {
		late = parts[k];
		/*
		 * Above one half, the board has aligned the piece to the later
		 * value.
		 */
		early = late > .5f;
		p = v + 18 - early;
		full = 1 / (early ? late : 1 - late);
		find_bits(p, late, full, &tr);
		if (trace_back(p, &tr, SHORT_BYTES, now) ||
		    trace_back(p, &tr, LONG_BYTES, now))
			return true;
	}
	return false;
}

static bool take_piece(const struct piece *f, double now)
{
	bool good = false;

	air.noise = f->noise;
	/* Level 0 marks a periodic status piece without a message. */
	if (f->level) {
		air.pieces++;
		good = read_piece(f, now);
	}

	/*
	 * Hold the displayed piece for 1.5 s if it was valid, otherwise 0.1 s.
	 */
	if (good || now - air.wave_at > (air.wave_good ? 1.5 : .1)) {
		memcpy(air.wave, f->p, PIECE);
		air.wave_good = good;
		air.wave_at = now;
		air.level = f->level;
	}
	return good;
}

/**
 * adsb_receive() - process one piece from the board
 * @raw: adsb_piece_size bytes, as received over USB
 * @now: time, seconds
 */
void adsb_receive(const uint8_t *raw, double now)
{
	struct piece f;

	memcpy(&f, raw, sizeof(f));
	take_piece(&f, now);
	adsb_status.load = f.load;
	adsb_status.gaps = f.gaps;
	adsb_status.lost = f.lost;
}

/*
 * Output
 */

/* Print the messages since the last call, one per line. */
void adsb_print_new(void)
{
	static unsigned int shown;
	const struct log_line *l;

	/* Older messages have been overwritten. */
	if (air.nlog - shown > LOG)
		shown = air.nlog - LOG;
	for (; shown < air.nlog; shown++) {
		l = &air.log[shown % LOG];
		printf("*%s; %s\n", l->hex, l->text);
		fflush(stdout);
	}
}

void adsb_print_status(void)
{
	fprintf(stderr,
		"\r%u pieces, %u messages, noise %u, cpu %d%% gaps %d lost %d \033[K",
		air.pieces, air.messages, air.noise, adsb_status.load,
		adsb_status.gaps, adsb_status.lost);
}

/* Snapshot of the state. The caller must free it. */
struct adsb *adsb_copy(void)
{
	struct adsb *a = malloc(sizeof(*a));

	if (a)
		*a = air;
	return a;
}

static void plane_json(const struct plane *p, double now, struct text *out)
{
	text_add(out, "{\"icao\":\"%06X\",\"n\":%u,\"age\":%.0f", p->icao, p->n,
		 now - p->seen);
	text_add(out, ",\"call\":\"%s\",\"squawk\":\"%s\",\"ground\":%s",
		 p->call, p->squawk, json_bool(p->ground));
	if (p->has_alt)
		text_add(out, ",\"alt\":%d", p->alt);
	if (p->has_speed)
		text_add(out, ",\"kt\":%d,\"track\":%d", p->kt, p->track);
	if (p->has_climb)
		text_add(out, ",\"climb\":%d", p->climb);
	if (p->has_pos)
		text_add(out, ",\"lat\":%.5f,\"lon\":%.5f", p->lat, p->lon);
	text_add(out, "}");
}

/* State as JSON for the web page. */
void adsb_json(const struct adsb *a, double now, struct text *out)
{
	const struct log_line *l;
	const struct plane *p;
	const char *comma = "";
	unsigned int i;

	text_add(out, "{\"messages\":%u,\"pieces\":%u", a->messages, a->pieces);
	text_add(out, ",\"level\":%u,\"noise\":%u,\"good\":%s,\"planes\":[",
		 a->level, a->noise, json_bool(a->wave_good));
	for (p = a->list; p < a->list + PLANES; p++) {
		/* A single message can be a false detection. */
		if (p->n < 2 || now - p->seen > 120)
			continue;
		text_add(out, "%s", comma);
		plane_json(p, now, out);
		comma = ",";
	}

	text_add(out, "],\"log\":[");
	for (i = 0; i < LOG && i < a->nlog; i++) {
		l = &a->log[(a->nlog - 1 - i) % LOG];
		text_add(out, "%s[%.0f,\"%s\",\"%s\"]", i ? "," : "",
			 now - l->at, l->hex, l->text);
	}

	text_add(out, "],\"wave\":[");
	for (i = 0; i < PIECE; i++)
		text_add(out, "%s%d", i ? "," : "", a->wave[i]);
	text_add(out, "]}");
}

/*
 * Self-test: synthetic raw samples pass through the detector of the board
 * (pulses.h) and the decoder.
 */

#define TEST_NOISE 4 /* standard deviation of I and Q, LSB */
#define TEST_MESSAGES 400
#define TEST_SAMPLES 8192 /* 512 us at 16 MS/s */
#define HEADER 16 /* units of 0.5 us before the first bit */
#define HALVES (HEADER + 2 * LONG_BITS)

static struct {
	struct piece piece;
	int good;
	int found;
	double now;
} test;

/* Callback of pulses_scan() for each piece. */
static void test_out(void)
{
	if (!test.piece.level)
		return;
	test.found++;
	test.good += take_piece(&test.piece, test.now);
}

/* Raw samples contain I and Q as 10-bit two's complement. */
static int to_10_bits(double v)
{
	return (int)clamp(lrint(v), -512, 511) & 1023;
}

static double gauss(void)
{
	return sqrt(-2 * log((rand() + 1.) / (RAND_MAX + 1.))) *
	       cos(2 * M_PI * rand() / RAND_MAX);
}

/* Mark the intervals of 0.5 us that contain a pulse. */
static void pulses_of(const char *hex, uint8_t *on)
{
	static const int start[] = { 0, 2, 7, 9 };
	const int bits = strlen(hex) * 4;
	unsigned int k;
	int i, v, one;
	char c;

	memset(on, 0, HALVES);
	for (k = 0; k < ARRAY_SIZE(start); k++)
		on[start[k]] = 1;
	for (i = 0; i < bits; i++) {
		c = hex[i / 4];
		v = c <= '9' ? c - '0' : c - 'A' + 10;
		one = v >> (3 - i % 4) & 1;
		on[HEADER + 2 * i + !one] = 1;
	}
}

/* Generate 512 us of noise with one message, or none if @hex is NULL. */
static void test_send(const char *hex, double amplitude)
{
	uint8_t on[HALVES] = { 0 };
	const int begin = 1600 + rand() % 64;
	const double turn = 2 * M_PI * rand() / RAND_MAX;
	uint32_t x[32];
	double a, w, re, im;
	int n, half;

	if (hex)
		pulses_of(hex, on);
	for (n = 0; n < TEST_SAMPLES; n++) {
		half = n >= begin ? (n - begin) / 8 : HALVES;
		a = half < HALVES && on[half] ? amplitude : 0;
		/* The carrier is at -4 MHz, with an offset of 100 kHz. */
		w = turn - M_PI / 2 * n + 2 * M_PI * n * 100e3 / 16e6;
		re = a * cos(w) + TEST_NOISE * gauss();
		im = a * sin(w) + TEST_NOISE * gauss();
		x[n % 32] = to_10_bits(re) | (uint32_t)to_10_bits(im) << 10;
		if (n % 32 < 31)
			continue;
		pulses_add32(x);
		if (npw == PBLOCK)
			pulses_scan(&test.piece, test_out);
	}
	test.now += TEST_SAMPLES / 16e6;
}

static bool test_silence(void)
{
	bool ok;
	int i;

	pulses_reset();
	for (i = 0; i < 2000; i++)
		test_send(NULL, 0);
	ok = test.found < 300 && !test.good;
	printf("%s ADS-B: 1 s of noise: %d pieces, %d messages\n",
	       ok ? "ok  " : "FAIL", test.found, test.good);
	return ok;
}

/* @db: SNR within a pulse of 0.5 us. @want: minimum percentage decoded. */
static bool test_strength(double db, int want)
{
	/* From "The 1090 Megahertz Riddle". */
	static const char *const known[] = {
		"8D4840D6202CC371C32CE0576098",
		"8D485020994409940838175B284F",
		"8D40621D58C382D690C8AC2863A7",
		"8D40621D58C386435CC412692AD6",
	};
	const double a = TEST_NOISE * sqrt(2 * pow(10, db / 10) / 8);
	bool ok;
	int i;

	test.good = 0;
	test.found = 0;
	for (i = 0; i < TEST_MESSAGES; i++)
		test_send(known[i % ARRAY_SIZE(known)], a);
	ok = test.good * 100 >= want * TEST_MESSAGES;
	printf("%s ADS-B: SNR %.0f dB, ", ok ? "ok  " : "FAIL",
	       db);
	printf("%.0f%% of the messages decoded, %d pieces for %d messages\n",
	       test.good * 100. / TEST_MESSAGES, test.found, TEST_MESSAGES);
	return ok;
}

/* Compare the decoded values with those given in the book. */
static bool test_contents(void)
{
	static const struct plane none = { .call = "-" };
	const struct plane *a = find_plane(0x4840d6, test.now, false);
	const struct plane *b = find_plane(0x485020, test.now, false);
	const struct plane *c = find_plane(0x40621d, test.now, false);
	bool ok;

	a = a ? a : &none;
	b = b ? b : &none;
	c = c ? c : &none;
	ok = !strcmp(a->call, "KLM1023") && b->kt == 159 && b->track == 183 &&
	     b->climb == -832 && c->alt == 38000 &&
	     fabs(c->lat - 52.26) < .01 && fabs(c->lon - 3.93) < .02;
	printf("%s ADS-B: callsign %s, speed %d kt %d deg %d ft/min, %d ft at %.4f %.4f\n",
	       ok ? "ok  " : "FAIL", a->call, b->kt, b->track, b->climb, c->alt,
	       c->lat, c->lon);
	return ok;
}

/* Return: number of failed tests. */
int adsb_test(void)
{
	int bad = 0;

	test.now = 1000;
	bad += !test_silence();
	bad += !test_strength(24, 98);
	bad += !test_strength(16, 90);
	bad += !test_strength(13, 50);
	bad += !test_contents();
	memset(&air, 0, sizeof(air));
	return bad;
}
