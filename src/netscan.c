// SPDX-License-Identifier: GPL-3.0-only
/*
 * Scan for Wi-Fi networks and Bluetooth LE devices, channel occupancy.
 *
 * The board alternates between its hardware decoders, which receive beacons and
 * advertisements, and sweeps, which measure the level of the channels. This
 * file schedules these steps and collects the results.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "firmware/main/nets.h"
#include "netscan.h"

#define NETS 400
#define CELLS 800 /* 1 MHz each: 2400-2499, then 5150-5849 */
#define CELLS_24 100 /* cells of the 2.4 GHz band */
#define LEVELS 256 /* per section of a sweep */

/**
 * struct net - one network or device
 * @ble: Bluetooth LE device, otherwise Wi-Fi network
 * @random: Bluetooth LE: random address, can change over time
 * @id: BSSID or device address
 * @name: sanitized for JSON
 * @info: encryption and generation, or manufacturer or service
 * @mhz: Wi-Fi: center of the primary channel
 * @dbm: RSSI, dBm
 * @n: number of packets received
 * @seen: time of the last packet, seconds
 */
struct net {
	bool ble;
	bool random;
	uint8_t id[6];
	char name[33];
	char info[40];
	int mhz;
	int dbm;
	unsigned int n;
	double seen;
};

/**
 * struct netscan - scan results
 * @list: networks and devices
 * @turns: number of completed receive intervals
 * @looks: number of sweep sections received: 2.4 GHz, 5 GHz
 * @at: frequency of the last completed interval, MHz
 * @step: STEP_...
 * @busy: occupancy per cell, averaged, 0 to 1
 * @loud: peak level per cell with slow decay, dB above the noise
 */
struct netscan {
	struct net list[NETS];
	unsigned int turns;
	unsigned int looks[2];
	int at;
	int step;
	float busy[CELLS];
	float loud[CELLS];
};

/* The values are part of the interface to the web page. */
enum {
	STEP_WIFI,
	STEP_LEVELS,
	STEP_BLE,
	STEP_WIFI5,
	STEP_LEVELS5,
	STEPS,
};

const size_t netscan_packet_size = sizeof(struct packet);

static struct netscan net;

/* The next step is due at this time or at this number of turns. */
static double step_until;
static unsigned int step_until_turns;

static const uint16_t wifi5_mhz[] = {
	5180, 5200, 5220, 5240, 5260, 5280, 5300, 5320, 5500,
	5520, 5540, 5560, 5580, 5600, 5620, 5640, 5660, 5680,
	5700, 5720, 5745, 5765, 5785, 5805, 5825,
};

/*
 * Packets
 */

/*
 * Look up an entry. If missing, add it in place of the least recently received.
 */
static struct net *find_net(bool ble, const uint8_t *id, double now)
{
	struct net *old = net.list;
	struct net *p;

	for (p = net.list; p < net.list + NETS; p++) {
		if (p->n && p->ble == ble && !memcmp(p->id, id, 6))
			return p;
		if (!p->n || (old->n && p->seen < old->seen))
			old = p;
	}
	*old = (struct net){ .ble = ble, .dbm = -127, .seen = now };
	memcpy(old->id, id, 6);
	return old;
}

/**
 * copy_name() - sanitize a received name
 * @to: 33 bytes
 * @from: untrusted data
 * @n: its length, bytes
 *
 * Control characters, quotes and backslashes are replaced by spaces, invalid
 * UTF-8 by question marks. The result is safe within a JSON string.
 */
static void copy_name(char *to, const uint8_t *from, int n)
{
	int i, len;
	uint8_t c;

	if (n > 32)
		n = 32;
	for (i = 0; i < n; i++) {
		c = from[i];
		to[i] = c < 32 || c == 127 || c == '"' || c == '\\' ? ' ' : c;
	}
	while (n && to[n - 1] == ' ')
		n--;

	for (i = 0; i < n; i += len) {
		len = utf8_valid((const uint8_t *)to + i, n - i);
		if (!len) {
			to[i] = '?';
			len = 1;
		}
	}
	to[n] = 0;
}

/**
 * struct beacon - information elements of a beacon
 * @name: SSID, not terminated, NULL: no such element
 * @name_len: length of @name
 * @channel: primary channel, 0: not specified
 * @rsn: RSN element present, WPA2 or later
 * @wpa: WPA element present
 * @sae: SAE supported, WPA3
 * @owe: OWE supported, encryption without password
 * @ht: HT capabilities present, 802.11n
 * @ax: HE capabilities present, 802.11ax
 */
struct beacon {
	const uint8_t *name;
	int name_len;
	int channel;
	bool rsn;
	bool wpa;
	bool sae;
	bool owe;
	bool ht;
	bool ax;
};

/* Search an RSN element for the suite 00-0F-AC:@type. */
static bool has_suite(const uint8_t *v, int n, int type)
{
	int i;

	for (i = 0; i + 4 <= n; i++) {
		if (!memcmp(v + i, "\x00\x0f\xac", 3) && v[i + 3] == type)
			return true;
	}
	return false;
}

/* @d: the frame. The elements start at byte 36: ID, length, value. */
static void read_beacon(const uint8_t *d, int len, struct beacon *b)
{
	const uint8_t *v;
	int i, n;

	for (i = 36; i + 2 <= len && i + 2 + d[i + 1] <= len; i += 2 + n) {
		n = d[i + 1];
		v = d + i + 2;
		switch (d[i]) {
		case 0:
			b->name = v;
			b->name_len = n;
			break;
		case 3:
			if (n == 1)
				b->channel = v[0];
			break;
		case 45:
			b->ht = true;
			break;
		case 48:
			b->rsn = true;
			/* SAE, FT-SAE, and both with variable hash length. */
			b->sae |= has_suite(v, n, 8) || has_suite(v, n, 9) ||
				  has_suite(v, n, 24) || has_suite(v, n, 25);
			b->owe |= has_suite(v, n, 18);
			break;
		case 61:
			if (n && !b->channel)
				b->channel = v[0];
			break;
		case 221:
			if (n >= 4 && !memcmp(v, "\x00\x50\xf2\x01", 4))
				b->wpa = true;
			break;
		case 255:
			if (n && v[0] == 35)
				b->ax = true;
			break;
		}
	}
}

/* @heard: receive frequency in MHz, returned if the channel is invalid. */
static int channel_mhz(int channel, int heard)
{
	if (channel == 14)
		return 2484;
	if (channel >= 1 && channel <= 13)
		return 2407 + 5 * channel;
	if (channel >= 32)
		return 5000 + 5 * channel;
	return heard;
}

static const char *encryption(const struct beacon *b, bool privacy)
{
	if (b->sae)
		return "WPA3";
	if (b->owe)
		return "OWE";
	if (b->rsn)
		return "WPA2";
	if (b->wpa)
		return "WPA";
	return privacy ? "WEP" : "open";
}

static void take_wifi(const struct packet *p, int len, double now)
{
	const uint8_t *d = p->data;
	struct beacon b = { 0 };
	const char *generation = "";
	struct net *q;
	int mhz;

	read_beacon(d, len, &b);
	mhz = channel_mhz(b.channel, p->mhz);
	q = find_net(false, d + 16, now);

	/*
	 * Reception on an adjacent channel yields a lower RSSI. Such a value is
	 * used only if it is higher, or if the entry is new or older than 20 s.
	 */
	if (abs(mhz - p->mhz) <= 2 || !q->n || now - q->seen > 20 ||
	    p->rssi > q->dbm)
		q->dbm = p->rssi;
	q->n++;
	q->seen = now;
	q->mhz = mhz;
	if (b.name && b.name_len && b.name[0])
		copy_name(q->name, b.name, b.name_len);

	if (b.ax)
		generation = ", Wi-Fi 6";
	else if (b.ht)
		generation = ", Wi-Fi 4+";
	snprintf(q->info, sizeof(q->info), "%s%s", encryption(&b, d[34] & 16),
		 generation);
}

struct known_id {
	uint16_t id;
	const char *name;
};

static const struct known_id ble_makers[] = {
	{ 0x004c, "Apple" },	 { 0x0006, "Microsoft" }, { 0x0075, "Samsung" },
	{ 0x00e0, "Google" },	 { 0x0087, "Garmin" },	  { 0x0059, "Nordic" },
	{ 0x02e5, "Espressif" }, { 0x0157, "Huami" },	  { 0x038f, "Xiaomi" },
	{ 0x009e, "Bose" },	 { 0x012d, "Sony" },	  { 0x0499, "Ruuvi" },
};

static const struct known_id ble_services[] = {
	{ 0xfcf1, "Google" },		{ 0xfd6f, "Exposure notice" },
	{ 0xfeaa, "Eddystone beacon" }, { 0xfeed, "Tile" },
	{ 0xfd5a, "Samsung tag" },	{ 0xfe2c, "Google fast pair" },
	{ 0x180d, "Heart rate" },	{ 0x181a, "Weather sensor" },
	{ 0xfcd2, "BTHome sensor" },	{ 0xfff6, "Matter" },
	{ 0xfe95, "Xiaomi" },
};

static const char *name_of(const struct known_id *list, size_t n,
			   unsigned int id)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (list[i].id == id)
			return list[i].name;
	}
	return NULL;
}

/* The byte after the company ID is the Apple message type. */
static const char *apple_kind(const uint8_t *v, int n)
{
	if (n <= 2)
		return "";
	switch (v[2]) {
	case 0x02:
		return " iBeacon";
	case 0x07:
		return " AirPods";
	case 0x12:
		return " Find My";
	default:
		return "";
	}
}

static void read_maker(struct net *q, const uint8_t *v, int n, unsigned int id)
{
	const char *name = name_of(ble_makers, ARRAY_SIZE(ble_makers), id);

	if (name)
		snprintf(q->info, sizeof(q->info), "%s%s", name,
			 id == 0x4c ? apple_kind(v, n) : "");
	else if (n >= 2)
		snprintf(q->info, sizeof(q->info), "company ID %04X", id);
}

static void read_service(struct net *q, unsigned int id)
{
	const char *name = name_of(ble_services, ARRAY_SIZE(ble_services), id);

	/* Manufacturer data takes precedence. */
	if (name && !*q->info)
		snprintf(q->info, sizeof(q->info), "%s", name);
}

static void take_ble(const struct packet *p, int len, double now)
{
	const uint8_t *d = p->data;
	struct net *q = find_net(true, d, now);
	const uint8_t *v;
	unsigned int id;
	int i, n;

	q->dbm = q->n ? (q->dbm * 3 + p->rssi) / 4 : p->rssi;
	q->n++;
	q->seen = now;
	q->random = p->more & 1;

	/* AD structures after the address: length, type, value. */
	for (i = 6; i + 1 < len && d[i] && i + 1 + d[i] <= len; i += 1 + d[i]) {
		n = d[i] - 1;
		v = d + i + 2;
		id = n >= 2 ? v[0] | v[1] << 8 : 0;
		switch (d[i + 1]) {
		case 0x08:
		case 0x09:
			copy_name(q->name, v, n);
			break;
		case 0x02:
		case 0x03:
		case 0x16:
			read_service(q, id);
			break;
		case 0xff:
			read_maker(q, v, n, id);
			break;
		}
	}
}

/**
 * netscan_receive() - process one packet from the board
 * @raw: netscan_packet_size bytes, as received over USB
 * @now: time, seconds
 */
void netscan_receive(const uint8_t *raw, double now)
{
	struct packet p;
	int len;

	memcpy(&p, raw, sizeof(p));
	len = p.len < sizeof(p.data) ? p.len : sizeof(p.data);
	if (p.kind == PACKET_TURN) {
		net.turns++;
		if (p.mhz)
			net.at = p.mhz;
	} else if (p.kind == PACKET_WIFI && len >= 36) {
		take_wifi(&p, len, now);
	} else if (p.kind == PACKET_BLE && len >= 6) {
		take_ble(&p, len, now);
	}
}

/*
 * Channel occupancy
 */

/* 10th percentile of the levels, an estimate of the noise floor. */
static int quiet_level(const uint8_t *level)
{
	int count[LEVELS] = { 0 };
	int i, sum = 0;

	for (i = 0; i < LEVELS; i++)
		count[level[i]]++;
	for (i = 0; i < 255; i++) {
		sum += count[i];
		if (sum >= 26)
			break;
	}
	return i;
}

/**
 * netscan_levels() - process one section of a sweep
 * @mhz: lower edge of the section, which is 20 MHz wide
 * @level: LEVELS values in 0.5 dB
 */
void netscan_levels(int mhz, const uint8_t *level)
{
	static float noise[2]; /* noise floor per band, 0.5 dB, rises slowly */
	int start, first, end, low, m, i, c, top;
	float db, busy;
	bool high, own;

	if (mhz >= 2400 && mhz < 2500)
		high = false;
	else if (mhz > 5150 - 20 && mhz < 5850)
		high = true;
	else
		return;
	start = high ? 5150 : 2400;
	first = high ? CELLS_24 : 0;
	end = high ? CELLS : CELLS_24;

	low = quiet_level(level);
	if (!noise[high] || low < noise[high])
		noise[high] = low;
	else
		noise[high] += (low - noise[high]) * .01f;
	net.looks[high]++;

	for (m = 0; m < 20; m++) {
		c = mhz + m - start + first;
		/* The first section at 5 GHz starts below the first cell. */
		if (c < first)
			continue;
		if (c >= end)
			break;
		top = 0;
		for (i = m * LEVELS / 20; i < (m + 1) * LEVELS / 20; i++) {
			if (level[i] > top)
				top = level[i];
		}
		db = (top - noise[high]) / 2;
		/* Ignore the harmonics of the 40 MHz crystal on the board. */
		own = (mhz + m) % 40 == 0 || (mhz + m) % 40 == 39;
		busy = db > 14 && !own;
		/*
		 * Short time constant for the first 300 sections, then a long
		 * one.
		 */
		net.busy[c] += (busy - net.busy[c]) *
			       (net.looks[high] < 300 ? .1f : .02f);
		if (db > net.loud[c])
			net.loud[c] = db;
		else
			net.loud[c] += (db - net.loud[c]) * .03f;
	}
}

/* Reset the occupancy statistics. The list of networks is kept. */
void netscan_forget_levels(void)
{
	memset(net.busy, 0, sizeof(net.busy));
	memset(net.loud, 0, sizeof(net.loud));
	memset(net.looks, 0, sizeof(net.looks));
}

/*
 * Scheduling
 */

/* Start with the first step at the next netscan_command(). */
void netscan_restart(void)
{
	net.step = STEPS - 1;
}

bool netscan_due(double now)
{
	return now > step_until || (int)(net.turns - step_until_turns) >= 0;
}

/* Number of receive intervals in a step. */
static unsigned int turns_in_step(int step)
{
	switch (step) {
	case STEP_WIFI:
		return 13;
	case STEP_BLE:
		return 1;
	case STEP_WIFI5:
		return ARRAY_SIZE(wifi5_mhz);
	default:
		return 1u << 30; /* sweeps are limited by time only */
	}
}

/* LO ratios at 5 GHz: 14/6 below 5590 MHz, 13/6 above. */
static void wifi5_command(struct text *out)
{
	unsigned int i;
	bool divider;
	int mhz;

	text_add(out, "\nW 120 0");
	for (i = 0; i < ARRAY_SIZE(wifi5_mhz); i++) {
		mhz = wifi5_mhz[i];
		divider = mhz >= 5590;
		text_add(out, " %d,%ld,%d", mhz,
			 lround(mhz * 6000. / (divider ? 13 : 14)), divider);
	}
	text_add(out, "\n");
}

/**
 * netscan_command() - advance to the next step
 * @job: combination of JOB_WIFI, JOB_WIFI5 and JOB_BLE, at least one
 * @now: time, seconds
 * @out: receives the command for the board
 */
void netscan_command(int job, double now, struct text *out)
{
	static const struct {
		int job;
		double seconds; /* maximum duration */
	} steps[STEPS] = {
		[STEP_WIFI] = { JOB_WIFI, 6 },
		[STEP_LEVELS] = { JOB_WIFI | JOB_BLE, 2.5 },
		[STEP_BLE] = { JOB_BLE, 4 },
		[STEP_WIFI5] = { JOB_WIFI5, 12 },
		[STEP_LEVELS5] = { JOB_WIFI5, 4 },
	};
	int c, mhz;

	do {
		net.step = (net.step + 1) % STEPS;
	} while (!(steps[net.step].job & job));
	step_until = now + steps[net.step].seconds;
	step_until_turns = net.turns + turns_in_step(net.step);

	switch (net.step) {
	case STEP_WIFI:
		text_add(out, "\nW 110 0");
		for (c = 1; c <= 13; c++) {
			mhz = channel_mhz(c, 0);
			text_add(out, " %d,%d,0", mhz, mhz * 1000);
		}
		text_add(out, "\n");
		break;
	case STEP_LEVELS:
		text_add(out, "\nS 45 1 2400-2500\n");
		break;
	case STEP_BLE:
		text_add(out, "\nW 100 2000\n");
		break;
	case STEP_WIFI5:
		wifi5_command(out);
		break;
	case STEP_LEVELS5:
		text_add(out, "\nS 60 1 5147-5367 5367-5847\n");
		break;
	}
}

/*
 * Output
 */

/* Frequency of the last completed receive interval, MHz. */
int netscan_mhz(void)
{
	return net.at;
}

/* Number of Wi-Fi networks, or of Bluetooth LE devices. */
int netscan_count(bool ble)
{
	int i, n = 0;

	for (i = 0; i < NETS; i++)
		n += net.list[i].seen && net.list[i].ble == ble;
	return n;
}

/* Snapshot of the results. The caller must free it. */
struct netscan *netscan_copy(void)
{
	struct netscan *copy = malloc(sizeof(*copy));

	if (copy)
		*copy = net;
	return copy;
}

static void net_json(const struct net *p, double now, struct text *out)
{
	text_add(out, "{\"ble\":%d,\"id\":\"%02X:%02X:%02X:%02X:%02X:%02X\"",
		 p->ble, p->id[0], p->id[1], p->id[2], p->id[3], p->id[4],
		 p->id[5]);
	text_add(out, ",\"name\":\"%s\",\"info\":\"%s\"", p->name, p->info);
	text_add(out, ",\"mhz\":%d,\"dbm\":%d,\"n\":%u", p->mhz, p->dbm, p->n);
	text_add(out, ",\"age\":%.0f,\"random\":%d}", now - p->seen, p->random);
}

/* Results as JSON for the web page. */
void netscan_json(const struct netscan *n, double now, struct text *out)
{
	const struct net *p;
	const char *comma = "";
	int i;

	text_add(out, "{\"step\":%d,\"looks\":[%u,%u],\"list\":[", n->step,
		 n->looks[0], n->looks[1]);
	for (p = n->list; p < n->list + NETS; p++) {
		if (!p->n || now - p->seen > 120)
			continue;
		text_add(out, "%s", comma);
		net_json(p, now, out);
		comma = ",";
	}

	text_add(out, "],\"busy\":[");
	for (i = 0; i < CELLS; i++)
		text_add(out, "%s%.3f", i ? "," : "", n->busy[i]);
	text_add(out, "],\"loud\":[");
	for (i = 0; i < CELLS; i++)
		text_add(out, "%s%.0f", i ? "," : "", n->loud[i]);
	text_add(out, "]}");
}
