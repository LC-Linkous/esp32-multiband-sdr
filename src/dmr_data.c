// SPDX-License-Identifier: GPL-3.0-only
/*
 * DMR packet data: text messages and positions.
 *
 * A header with source, destination and block count precedes the data blocks,
 * which often contain an IPv4/UDP packet. The UDP payload is specific to the
 * manufacturer, therefore it is searched for text and for positions. Formats:
 * ETSI TS 102 361-1, -3 and -4.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dmr_data.h"
#include "dmr_fec.h"
#include "util.h"

/* Data packet format (DPF). */
enum {
	FORMAT_UDT = 0,
	FORMAT_RESPONSE = 1,
	FORMAT_UNCONFIRMED = 2,
	FORMAT_CONFIRMED = 3,
	FORMAT_SHORT = 13,
	FORMAT_SHORT_RAW = 14,
	FORMAT_MAKER = 15,
};

/* Service access point (SAP) identifier. */
enum {
	SAP_UDP_SHORT = 3, /* UDP/IP with compressed header */
	SAP_IP = 4,
	SAP_SHORT = 10,
};

/* Format of unified data transport (UDT) blocks. */
enum {
	UDT_BCD = 2,
	UDT_ISO7 = 3,
	UDT_ISO8 = 4,
	UDT_NMEA = 5,
	UDT_UTF16 = 7,
	UDT_LIP = 11,
};

#define PORT_LIP 5017
#define LIP_HEADER 4 /* bits: PDU type (0: short report), time elapsed */

static int format_of(const struct dmr_data *d)
{
	return d->header[0] & 15;
}

static void add_info(struct packet_entry *p, const char *s)
{
	struct text t = {
		.buf = p->info,
		.size = sizeof(p->info),
		.len = strlen(p->info),
	};

	text_add(&t, "%s", s);
}

/*
 * Positions
 */

static void set_place(struct packet_entry *p, double lat, double lon)
{
	/* Written so that NaN, which sscanf() accepts, is rejected as well. */
	if (!(fabs(lat) <= 90 && fabs(lon) <= 180))
		return;
	p->has_place = true;
	p->lat = lat;
	p->lon = lon;
}

/* NMEA: $GPRMC,time,A,5920.5000,N,01803.2500,E,speed,course,date,... */
static bool read_rmc(struct packet_entry *p, const char *s)
{
	double lat, lon, knots = 0, course = 0;
	char ns, ew, note[40];

	if (sscanf(s, "$G%*1cRMC,%*[^,],A,%lf,%c,%lf,%c,%lf,%lf", &lat, &ns,
		   &lon, &ew, &knots, &course) < 4)
		return false;
	lat = from_minutes(lat);
	lon = from_minutes(lon);
	set_place(p, ns == 'S' ? -lat : lat, ew == 'W' ? -lon : lon);
	snprintf(note, sizeof(note), ", %.0f km/h, %.0f degrees", knots * 1.852,
		 course);
	add_info(p, note);
	return true;
}

/* N5920.5000E01803.2500 */
static bool read_short_place(struct packet_entry *p, const char *s)
{
	int d1, m1, f1, d2, m2, f2;
	double lat, lon;
	char ns, ew;

	if (sscanf(s, "%c%2d%2d%*c%4d%c%3d%2d%*c%4d", &ns, &d1, &m1, &f1, &ew,
		   &d2, &m2, &f2) != 8)
		return false;
	if ((ns != 'N' && ns != 'S') || (ew != 'E' && ew != 'W'))
		return false;
	lat = d1 + (m1 + f1 / 1e4) / 60;
	lon = d2 + (m2 + f2 / 1e4) / 60;
	set_place(p, ns == 'S' ? -lat : lat, ew == 'W' ? -lon : lon);
	return true;
}

/* Search for a position in text form. */
static bool find_place(struct packet_entry *p, const uint8_t *data, int n)
{
	char s[256];
	int i, len;

	for (i = 0; i + 16 < n; i++) {
		if (data[i] != '$' && data[i] != 'N' && data[i] != 'S')
			continue;
		len = n - i < (int)sizeof(s) - 1 ? n - i : (int)sizeof(s) - 1;
		memcpy(s, data + i, len);
		s[len] = 0;
		s[strcspn(s, "\r\n")] = 0;
		if (read_rmc(p, s) || read_short_place(p, s)) {
			packet_set_text(p, (uint8_t *)s, strlen(s));
			return true;
		}
	}
	return false;
}

/* Binary NMEA format: TS 102 361-4, table B.7. */
static void read_nmea_bits(struct packet_entry *p, const uint8_t *data)
{
	uint8_t bit[96];
	double lat, lon;
	char note[40];
	int i;

	for (i = 0; i < 12; i++)
		bits_put(bit + 8 * i, data[i], 8);
	if (bit[0]) {
		add_info(p, ", position, encrypted");
		return;
	}
	if (!bit[3]) {
		add_info(p, ", position, no GPS fix");
		return;
	}
	lat = bits_get(bit + 11, 7) +
	      (bits_get(bit + 18, 6) + bits_get(bit + 24, 14) / 1e4) / 60;
	lon = bits_get(bit + 38, 8) +
	      (bits_get(bit + 46, 6) + bits_get(bit + 52, 14) / 1e4) / 60;
	set_place(p, bit[1] ? lat : -lat, bit[2] ? lon : -lon);
	snprintf(note, sizeof(note), ", position, %.0f km/h",
		 bits_get(bit + 4, 7) * 1.852);
	add_info(p, note);
}

/**
 * dmr_lip() - decode a short location report (ETSI TS 100 392-18-1)
 * @p: log entry, receives the position
 * @data: report
 * @n: length of @data, bytes
 * @at: bit offset of the longitude
 *
 * Return: false if @data is too short.
 */
bool dmr_lip(struct packet_entry *p, const uint8_t *data, int n, int at)
{
	uint8_t bit[96];
	int32_t lat, lon;
	double speed;
	char note[60];
	int i, v;

	if (n > 12)
		n = 12;
	if (8 * n < at + 63)
		return false;
	for (i = 0; i < n; i++)
		bits_put(bit + 8 * i, data[i], 8);
	lon = bits_get(bit + at, 25) << 7;
	lat = bits_get(bit + at + 25, 24) << 8;
	set_place(p, lat / 4294967296. * 180, lon / 4294967296. * 360);

	/*
	 * Speed: km/h below 29, exponential above, 127: unknown. Direction in
	 * steps of 22.5 degrees.
	 */
	v = bits_get(bit + at + 52, 7);
	speed = v < 29 ? v : 16 * pow(1.038, v - 13);
	i = snprintf(note, sizeof(note), ", position");
	if (v < 127)
		snprintf(note + i, sizeof(note) - i,
			 ", %.0f km/h, %.0f degrees", speed,
			 bits_get(bit + at + 59, 4) * 22.5);
	add_info(p, note);
	return true;
}

/*
 * Text
 */

/* Latin letters, common punctuation and the euro sign. */
static bool is_letter(unsigned int c)
{
	return c == '\n' || c == '\r' || (c >= 0x20 && c < 0x7f) ||
	       (c >= 0xa0 && c < 0x250) || (c >= 0x2010 && c < 0x2027) ||
	       c == 0x20ac;
}

/**
 * find_text() - search for UTF-16 text
 * @p: log entry, receives the text
 * @data: payload
 * @n: length of @data, bytes
 *
 * Most radios send UTF-16, some of them little endian, after a header specific
 * to the manufacturer. The longest run of valid characters in either byte order
 * and alignment is used.
 *
 * Return: false if there are no two consecutive valid characters.
 */
static bool find_text(struct packet_entry *p, const uint8_t *data, int n)
{
	int little, from, i, run, best = 0, best_at = 0;
	bool best_little = false;
	unsigned int c;

	for (little = 0; little < 2; little++) {
		for (from = 0; from < 2; from++) {
			run = 0;
			for (i = from; i + 1 < n; i += 2) {
				c = data[i + little] << 8 | data[i + !little];
				run = is_letter(c) ? run + 1 : 0;
				if (run > best) {
					best = run;
					best_at = i - 2 * (run - 1);
					best_little = little;
				}
			}
		}
	}
	/* The header can end with a line break. */
	while (best && (data[best_at + best_little] << 8 |
			data[best_at + !best_little]) < 32) {
		best_at += 2;
		best--;
	}
	if (best) {
		packet_set_utf16(p, data + best_at, best, best_little);
		return best > 1;
	}
	return false;
}

/* Search for the longest run of printable ASCII, at least 5 characters. */
static bool find_ascii(struct packet_entry *p, const uint8_t *data, int n)
{
	int i, run = 0, best = 0, best_at = 0;

	for (i = 0; i < n; i++) {
		run = data[i] >= 32 && data[i] < 127 ? run + 1 : 0;
		if (run > best) {
			best = run;
			best_at = i - run + 1;
		}
	}
	if (best < 5)
		return false;
	packet_set_text(p, data + best_at, best);
	return true;
}

/* Decode packed characters. @size: 4 (BCD), 7 or 8 bits per character. */
static void read_small_letters(struct packet_entry *p, const uint8_t *data,
			       int n, int size)
{
	static const char digits[] = "0123456789*#    ";
	uint8_t bit[8 * 48], out[96];
	int i, c, count = 0;

	n = n < 48 ? n : 48;
	for (i = 0; i < n; i++)
		bits_put(bit + 8 * i, data[i], 8);
	for (i = 0; i + size <= 8 * n && count + 2 < (int)sizeof(out);
	     i += size) {
		c = bits_get(bit + i, size);
		if (!c && size > 4)
			break;
		if (size == 4)
			c = digits[c];
		if (c < 0x80) {
			out[count++] = c;
		} else {
			out[count++] = 0xc0 | c >> 6;
			out[count++] = 0x80 | (c & 63);
		}
	}
	packet_set_text(p, out, count);
}

/*
 * Payload
 */

/* Log the service of a UDP port. Return: true if the payload can be text. */
static bool add_port(struct packet_entry *p, int port)
{
	static const struct {
		int port;
		const char *name;
		bool text;
	} ports[] = {
		{ 4001, ", Motorola location", false },
		{ 4005, ", Motorola registration", false },
		{ 4007, ", Motorola text message", true },
		{ 5007, ", Vertex text message", true },
		{ 5016, ", text message", true },
		{ PORT_LIP, ", location", false },
	};
	char note[32];
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(ports); i++) {
		if (ports[i].port == port) {
			add_info(p, ports[i].name);
			return ports[i].text;
		}
	}
	snprintf(note, sizeof(note), ", UDP port %d", port);
	add_info(p, note);
	return true;
}

/* Search for a position, then for UTF-16, then for ASCII text. */
static void read_payload(struct packet_entry *p, const uint8_t *data, int n)
{
	if (!find_place(p, data, n) && !find_text(p, data, n))
		find_ascii(p, data, n);
}

static void read_port(struct packet_entry *p, int port, const uint8_t *data,
		      int n)
{
	if (add_port(p, port))
		read_payload(p, data, n);
	else if (port == PORT_LIP && n && !(data[0] >> 6))
		dmr_lip(p, data, n, LIP_HEADER);
}

static void read_ip(struct packet_entry *p, const uint8_t *data, int n)
{
	const int head = (data[0] & 15) * 4;
	const uint8_t *udp = data + head;

	if (n < head + 8 || data[0] >> 4 != 4 || data[9] != 17) {
		read_payload(p, data, n);
		return;
	}
	read_port(p, udp[2] << 8 | udp[3], udp + 8, n - head - 8);
}

/*
 * Compressed UDP/IPv4 header with 7-bit port identifiers. A full port number
 * follows for each identifier that is 0.
 */
static void read_short_udp(struct packet_entry *p, const uint8_t *data, int n)
{
	const int from = data[3] & 127, to = data[4] & 127;
	int at = 5, port = 0;

	if (n < 9)
		return;
	if (!from)
		at += 2;
	if (!to) {
		port = data[at] << 8 | data[at + 1];
		at += 2;
	} else if (to == 1) {
		port = 5016;
	} else if (to == 2) {
		port = PORT_LIP;
	}
	read_port(p, port, data + at, n - at);
}

static void read_udt(struct dmr_data *d)
{
	struct packet_entry *p = &d->entry;
	const uint8_t *data = d->data;
	const int stored = data[d->n - 2] << 8 | data[d->n - 1];
	const int n = d->n - 2 - (d->header[8] >> 3) / 2;

	if (dmr_crc16(data, d->n - 2) != stored)
		d->bad = true;
	switch (d->header[1] & 15) {
	case UDT_BCD:
		read_small_letters(p, data, n, 4);
		break;
	case UDT_ISO7:
		read_small_letters(p, data, n, 7);
		break;
	case UDT_ISO8:
		read_small_letters(p, data, n, 8);
		break;
	case UDT_NMEA:
		read_nmea_bits(p, data);
		break;
	case UDT_LIP:
		dmr_lip(p, data, n, LIP_HEADER);
		break;
	case UDT_UTF16:
		packet_set_utf16(p, data, n / 2, false);
		break;
	default:
		read_payload(p, data, n);
		break;
	}
}

/* All formats except UDT end with a CRC-32 over all blocks. */
static void read_packet(struct dmr_data *d)
{
	struct packet_entry *p = &d->entry;
	const uint8_t *end = d->data + d->n - 4;
	const uint32_t stored = (uint32_t)end[3] << 24 | end[2] << 16 |
				end[1] << 8 | end[0];
	const int format = format_of(d);
	int n = d->n - 4;

	if (dmr_crc32(d->data, n) != stored)
		d->bad = true;

	/* Remove the padding of the last block. */
	if (format == FORMAT_SHORT || format == FORMAT_SHORT_RAW)
		n -= d->header[9] / 8;
	else
		n -= (d->header[0] & 0x10) | (d->header[1] & 15);
	if (n <= 0)
		return;

	switch (d->header[1] >> 4) {
	case SAP_IP:
		read_ip(p, d->data, n);
		break;
	case SAP_UDP_SHORT:
		read_short_udp(p, d->data, n);
		break;
	default:
		read_payload(p, d->data, n);
		break;
	}
}

/**
 * dmr_data_end() - finish a packet, decode and log the received blocks
 * @d: packet
 */
void dmr_data_end(struct dmr_data *d)
{
	struct packet_entry *p = &d->entry;

	if (!d->on)
		return;
	d->on = false;
	if (d->left)
		d->bad = true;
	if (d->n >= 12) {
		if (format_of(d) == FORMAT_UDT)
			read_udt(d);
		else
			read_packet(d);
	}
	if (d->left)
		add_info(p, ", incomplete");
	p->crc = d->bad ? CRC_UNKNOWN : CRC_RIGHT;
	packet_set_data(p, d->n ? d->data : d->header, d->n ? d->n : 12);
	packet_log_add(p);
}

/* Return: number of blocks that follow the header. */
static int count_blocks(const uint8_t *h)
{
	switch (h[0] & 15) {
	case FORMAT_UDT:
		return (h[8] & 3) + 1;
	case FORMAT_SHORT:
	case FORMAT_SHORT_RAW:
		return (h[0] & 0x30) | (h[1] & 15);
	case FORMAT_MAKER:
		return 0;
	default:
		return h[8] & 127;
	}
}

/**
 * dmr_data_header() - start a data packet
 * @d: packet
 * @header: 12 bytes with valid CRC
 * @entry: log entry with the common fields filled in
 */
void dmr_data_header(struct dmr_data *d, const uint8_t *header,
		     const struct packet_entry *entry)
{
	const int to = header[2] << 16 | header[3] << 8 | header[4];
	const int from = header[5] << 16 | header[6] << 8 | header[7];
	char note[60];

	/* A proprietary second header belongs to the current packet. */
	if (d->on && (header[0] & 15) == FORMAT_MAKER) {
		if (!--d->left)
			dmr_data_end(d);
		return;
	}
	dmr_data_end(d);

	memcpy(d->header, header, sizeof(d->header));
	d->entry = *entry;
	d->left = count_blocks(header);
	d->last = -1;
	d->bad = false;
	d->n = 0;
	d->on = true;
	snprintf(note, sizeof(note), ", data %d to %s%d", from,
		 header[0] & 0x80 ? "group " : "", to);
	add_info(&d->entry, note);
	if (format_of(d) == FORMAT_RESPONSE) {
		/* Response packet: ACK, or NACK/SACK if the class is not 0. */
		add_info(&d->entry,
			 header[9] >> 6 ? ", retransmission request" : ", acknowledged");
	}
	if (!d->left)
		dmr_data_end(d);
}

/**
 * dmr_data_block() - append a block to a packet
 * @d: packet
 * @type: data type, DMR_RATE_*
 * @block: 12, 18 or 24 bytes, depending on @type
 * @ok: FEC decoding succeeded
 */
void dmr_data_block(struct dmr_data *d, int type, const uint8_t *block, bool ok)
{
	const int mask = type == DMR_RATE_12 ? 0x0f0 :
			 type == DMR_RATE_34 ? 0x1ff :
					       0x10f;
	int size = type == DMR_RATE_12 ? 12 : type == DMR_RATE_34 ? 18 : 24;
	const int number = block[0] >> 1;
	bool right;
	int crc;

	if (!d->on)
		return;
	if (!ok)
		d->bad = true;

	/* Confirmed data: each block has a serial number and a CRC-9. */
	if (format_of(d) == FORMAT_CONFIRMED) {
		crc = (block[0] & 1) << 8 | block[1];
		right = (dmr_crc9(block, size) ^ mask) == crc;
		/* Drop a repeated block. */
		if (right && number == d->last)
			return;
		if (right)
			d->last = number;
		else
			d->bad = true;
		block += 2;
		size -= 2;
	}
	if (d->n + size <= (int)sizeof(d->data)) {
		memcpy(d->data + d->n, block, size);
		d->n += size;
	}
	if (!--d->left)
		dmr_data_end(d);
}
