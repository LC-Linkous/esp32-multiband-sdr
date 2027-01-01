// SPDX-License-Identifier: GPL-3.0-only
/*
 * Decoder for drone Remote ID according to ASTM F3411 and ASD-STAN EN 4709-002.
 *
 * A message has 25 bytes. Bluetooth LE legacy advertisements carry one message,
 * Wi-Fi a message pack of up to 9, in a beacon or in a NAN action frame.
 */
#include <stdio.h>
#include <string.h>

#include "firmware/main/nets.h"
#include "remote_id.h"
#include "util.h"

#define MESSAGE 25
#define PACK_MAX 9
#define ID_MAX 20 /* characters in an ID */

enum {
	BASIC_ID = 0,
	LOCATION = 1,
	SIGNATURE = 2,
	SELF_ID = 3,
	SYSTEM = 4,
	OPERATOR_ID = 5,
	PACK = 15,
};

static int get16(const uint8_t *d)
{
	return d[0] | d[1] << 8;
}

/* Latitude or longitude, degrees. Encoded in units of 1e-7 degrees. */
static double get_angle(const uint8_t *d)
{
	return (int32_t)(get16(d) | (uint32_t)get16(d + 2) << 16) * 1e-7;
}

static bool place_right(double lat, double lon)
{
	return (lat || lon) && lat >= -90 && lat <= 90 && lon >= -180 &&
	       lon <= 180;
}

/* @v: units of 0.5 m, offset -1000 m. 0: unknown. */
static void add_height(struct text *t, const char *word, int v)
{
	if (v)
		text_add(t, ", %s %.0f m", word, v * .5 - 1000);
}

static void add_id(struct text *t, const char *word, const uint8_t *d)
{
	const int n = strnlen((const char *)d, ID_MAX);

	text_add(t, "; %s %.*s", word, n, (const char *)d);
	if (!n)
		text_add(t, "(empty)");
}

static void add_location(struct text *t, const uint8_t *d,
			 struct packet_entry *out)
{
	static const char *const status[] = { "status undefined", "on the ground",
					      "airborne", "emergency",
					      "Remote ID failure" };
	const int s = d[1] >> 4, way = d[2] + (d[1] & 2 ? 180 : 0);
	const double lat = get_angle(d + 5), lon = get_angle(d + 9);

	text_add(t, "; %s", s < (int)ARRAY_SIZE(status) ? status[s] : "?");
	if (place_right(lat, lon)) {
		text_add(t, ", at %.5f %.5f", lat, lon);
		out->has_place = true;
		out->lat = lat;
		out->lon = lon;
	} else {
		text_add(t, ", no position");
	}
	add_height(t, "altitude", get16(d + 15));
	add_height(t, d[1] & 4 ? "above ground" : "above take-off",
		   get16(d + 17));
	if (d[3] != 255)
		text_add(t, ", %.1f m/s",
			 d[1] & 1 ? d[3] * .75 + 63.75 : d[3] * .25);
	if (way <= 360)
		text_add(t, " to %d degrees", way);
}

/* Types 1 and 2 are text, the others are binary. */
static void add_basic_id(struct text *t, const uint8_t *d)
{
	static const struct {
		const char *name;
		int bytes; /* 0: text */
	} types[] = {
		{ "ID", 0 },
		{ "serial number", 0 },
		{ "registration", 0 },
		{ "flight UUID", 16 },
		{ "session ID", 20 },
	};
	const unsigned int type = d[1] >> 4;
	int i;

	if (type >= ARRAY_SIZE(types) || !types[type].bytes) {
		add_id(t, types[type < ARRAY_SIZE(types) ? type : 0].name,
		       d + 2);
		return;
	}
	text_add(t, "; %s ", types[type].name);
	for (i = 0; i < types[type].bytes; i++)
		text_add(t, "%02x", d[2 + i]);
}

/*
 * The operator position is only added to the text. The position fields of the
 * log entry are reserved for the drone.
 */
static void add_system(struct text *t, const uint8_t *d)
{
	const double lat = get_angle(d + 2), lon = get_angle(d + 6);

	text_add(t, "; %s", d[1] & 3 ? "operator" : "take-off");
	if (place_right(lat, lon))
		text_add(t, " at %.5f %.5f", lat, lon);
	else
		text_add(t, " position unknown");
	if ((d[1] >> 2 & 7) == 1 && d[17] & 15)
		text_add(t, ", class C%d", (d[17] & 15) - 1);
}

static void add_message(struct text *t, const uint8_t *d,
			struct packet_entry *out)
{
	switch (d[0] >> 4) {
	case BASIC_ID:
		add_basic_id(t, d);
		break;
	case LOCATION:
		add_location(t, d, out);
		break;
	case SIGNATURE:
		text_add(t, "; part of a signature");
		break;
	case SELF_ID:
		text_add(t, "; description: %.*s", (int)strnlen((char *)d + 2, 23),
			 (const char *)d + 2);
		break;
	case SYSTEM:
		add_system(t, d);
		break;
	case OPERATOR_ID:
		add_id(t, "operator", d + 2);
		break;
	}
}

/* @n: number of bytes received. Return: false if there is no message. */
static bool add_messages(struct text *t, const uint8_t *d, int n,
			 struct packet_entry *out)
{
	int i, count = 1;

	if (n >= 3 && d[0] >> 4 == PACK) {
		if (d[1] != MESSAGE || !d[2] || d[2] > PACK_MAX)
			return false;
		count = d[2];
		d += 3;
		n -= 3;
	}
	if (n < MESSAGE)
		return false;
	text_add(t, "Remote ID");
	for (i = 0; i < count && (i + 1) * MESSAGE <= n; i++)
		add_message(t, d + i * MESSAGE, out);
	if (i < count)
		text_add(t, "; truncated");
	return true;
}

/* Beacon: vendor-specific element with OUI FA-0B-BC, type 0x0d. */
static bool read_beacon(struct text *t, const uint8_t *d, int n,
			struct packet_entry *out)
{
	int i, len;

	for (i = 36; i + 7 <= n; i += 2 + d[i + 1]) {
		if (d[i] != 221 || d[i + 1] < 5 ||
		    memcmp(d + i + 2, "\xfa\x0b\xbc\x0d", 4))
			continue;
		len = d[i + 1] - 5;
		if (len > n - i - 7)
			len = n - i - 7;
		return add_messages(t, d + i + 7, len, out);
	}
	return false;
}

/*
 * NAN action frame: the message pack follows the service ID after a variable
 * number of attribute bytes.
 */
static bool read_action(struct text *t, const uint8_t *d, int n,
			struct packet_entry *out)
{
	int i, k;

	for (i = 24; i + 6 <= n; i++) {
		if (memcmp(d + i, "\x88\x69\x19\x9d\x92\x09", 6))
			continue;
		for (k = i + 6; k < i + 16 && k + 3 <= n; k++) {
			if (d[k] >> 4 == PACK && d[k + 1] == MESSAGE &&
			    add_messages(t, d + k, n - k, out))
				return true;
		}
	}
	return false;
}

/**
 * remote_id_frame() - decode Remote ID in an 802.11 frame
 * @d: the frame
 * @n: number of bytes received
 * @out: text and position are set, other fields are not modified
 *
 * Return: false if there is no Remote ID, @out is not modified in this case.
 */
bool remote_id_frame(const uint8_t *d, int n, struct packet_entry *out)
{
	char buf[PACKET_TEXT];
	struct text t = { .buf = buf, .size = sizeof(buf) };
	bool found = false;

	if (n < 36)
		return false;
	if (d[0] == 0x80)
		found = read_beacon(&t, d, n, out);
	else if (d[0] == 0xd0)
		found = read_action(&t, d, n, out);
	if (!found)
		return false;
	text_add(&t, " from %02x:%02x:%02x:%02x:%02x:%02x", d[10], d[11],
		 d[12], d[13], d[14], d[15]);
	packet_set_text(out, (uint8_t *)buf, t.len);
	return true;
}

/* @d: device address, then AD structures: length, type, value. */
static bool read_ble(const uint8_t *d, int n, struct packet_entry *out)
{
	char buf[PACKET_TEXT];
	struct text t = { .buf = buf, .size = sizeof(buf) };
	int i;

	for (i = 6; i + 6 <= n && d[i]; i += 1 + d[i]) {
		if (d[i] < 5 + MESSAGE || i + 1 + d[i] > n ||
		    memcmp(d + i + 1, "\x16\xfa\xff\x0d", 4))
			continue;
		if (!add_messages(&t, d + i + 6, d[i] - 5, out))
			return false;
		text_add(&t, " from %02x:%02x:%02x:%02x:%02x:%02x", d[0], d[1],
			 d[2], d[3], d[4], d[5]);
		packet_set_text(out, (uint8_t *)buf, t.len);
		return true;
	}
	return false;
}

/**
 * remote_id_packet() - decode Remote ID in a packet of the network scan
 * @raw: struct packet, as received over USB
 * @out: the decoded packet, cleared first
 *
 * Return: false if there is no Remote ID.
 */
bool remote_id_packet(const uint8_t *raw, struct packet_entry *out)
{
	struct packet p;
	struct text t = { .buf = out->info, .size = sizeof(out->info) };
	int n;

	memcpy(&p, raw, sizeof(p));
	n = p.len < sizeof(p.data) ? p.len : sizeof(p.data);
	memset(out, 0, sizeof(*out));
	if (p.kind == PACKET_WIFI ? !remote_id_frame(p.data, n, out) :
				    p.kind != PACKET_BLE ||
					    !read_ble(p.data, n, out))
		return false;
	out->at = unix_time();
	out->khz = p.kind == PACKET_WIFI ? p.mhz * 1e3 : 2402e3;
	out->crc = CRC_RIGHT;
	snprintf(out->kind, sizeof(out->kind), "%s",
		 p.kind == PACKET_WIFI ? "Wi-Fi" : "Bluetooth");
	text_add(&t, "%d dBm, %d bytes", p.rssi, n);
	packet_set_data(out, p.data, n);
	return true;
}

/*
 * Self-test with synthetic packets
 */

static const uint8_t test_id[MESSAGE] = "\x02\0221581TEST000000000000";
static const uint8_t test_operator[MESSAGE] = "\x52\0FIN87astrdge12k8";
/*
 * 60.1234567 N, 24.7654321 E, altitude 120 m, 50 m above take-off, 5 m/s, track
 * 270 degrees.
 */
static const uint8_t test_place[MESSAGE] = {
	0x12, 0x22, 90, 20, 0, 0x87, 0x1c, 0xd6, 0x23, 0xb1, 0xe7, 0xc2, 0x0e,
	0, 0, 0xc0, 0x08, 0x34, 0x08,
};

static bool test_wifi(bool action)
{
	static const uint8_t service[] = { 0x04, 0x09, 0x50, 0x6f, 0x9a,
					   0x13, 0x03, 0x58, 0,	   0x88,
					   0x69, 0x19, 0x9d, 0x92, 0x09,
					   1,	 0,    0x10, 0x4f, 7 };
	struct packet p = { .kind = PACKET_WIFI, .mhz = 2437, .rssi = -40 };
	struct packet_entry e;
	uint8_t *d = p.data;
	int n = 24;

	d[0] = action ? 0xd0 : 0x80;
	if (action) {
		memcpy(d + n, service, sizeof(service));
		n += sizeof(service);
	} else {
		n = 36;
		memcpy(d + n, "\0\4TEST\xdd\x53\xfa\x0b\xbc\x0d\7", 13);
		n += 13;
	}
	memcpy(d + n, "\xf2\x19\3", 3);
	memcpy(d + n + 3, test_id, MESSAGE);
	memcpy(d + n + 3 + MESSAGE, test_place, MESSAGE);
	memcpy(d + n + 3 + 2 * MESSAGE, test_operator, MESSAGE);
	p.len = n + 3 + 3 * MESSAGE;
	if (!remote_id_packet((uint8_t *)&p, &e) ||
	    !strstr(e.text, "serial number 1581TEST000000000000;") ||
	    !strstr(e.text, "airborne, at 60.12346 24.76543, altitude 120 m") ||
	    !strstr(e.text, "above take-off 50 m, 5.0 m/s to 270 degrees") ||
	    !strstr(e.text, "operator FIN87astrdge12k8 from") || !e.has_place)
		return false;
	/* A truncated pack, then an invalid message size. */
	p.len -= 10;
	if (!remote_id_packet((uint8_t *)&p, &e) ||
	    !strstr(e.text, "truncated") || strstr(e.text, "FIN87"))
		return false;
	d[n + 1] = 24;
	return !remote_id_packet((uint8_t *)&p, &e);
}

static bool test_ble(void)
{
	struct packet p = { .kind = PACKET_BLE, .len = 6 + 31 };
	struct packet_entry e;

	memcpy(p.data + 6, "\x1e\x16\xfa\xff\x0d\1", 6);
	memcpy(p.data + 12, test_operator, MESSAGE);
	if (!remote_id_packet((uint8_t *)&p, &e) ||
	    !strstr(e.text, "operator FIN87astrdge12k8 from"))
		return false;
	p.len--;
	return !remote_id_packet((uint8_t *)&p, &e);
}

/* Binary IDs contain zero bytes. */
static bool test_binary(void)
{
	static const uint8_t id[MESSAGE] = {
		0x02, 0x32, 0x55, 0x0e, 0x84, 0, 0xe2, 0x9b, 0x41, 0xd4,
		0xa7, 0x16, 0x44, 0x66, 0x55, 0x44, 0, 0,
	};
	struct packet p = { .kind = PACKET_BLE, .len = 6 + 31 };
	struct packet_entry e;

	memcpy(p.data + 6, "\x1e\x16\xfa\xff\x0d\1", 6);
	memcpy(p.data + 12, id, MESSAGE);
	return remote_id_packet((uint8_t *)&p, &e) &&
	       strstr(e.text, "flight UUID 550e8400e29b41d4a716446655440000");
}

int remote_id_test(void)
{
	const bool ok = test_wifi(false) && test_wifi(true) && test_ble() &&
			test_binary();

	printf("%s Remote ID\n", ok ? "ok  " : "FAIL");
	return !ok;
}
