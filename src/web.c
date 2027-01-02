// SPDX-License-Identifier: GPL-3.0-only
/*
 * HTTP server for the web page.
 *
 * Each request is handled in a separate thread. The threads read copies of the
 * state and store new settings in @web, which the main loop applies.
 *
 * Protection against requests from other web sites through the browser: the
 * Host header must match (DNS rebinding), and POST /set requires the header
 * X-Sdr, which other origins cannot send without CORS permission.
 */
/* Sizes of files over 2 GB, also on Windows. */
#define _FILE_OFFSET_BITS 64

#include <complex.h>
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#include "adsb.h"
#include "audio.h"
#include "demod.h"
#include "folder.h"
#include "net.h"
#include "netscan.h"
#include "packets.h"
#include "web.h"

#define SPECTRUM_MEAN 19 /* FFTs averaged: approx. 10 spectra per second */
#define FILE_MAX 1048576
#define CLIENTS_MAX 32 /* simultaneous connections */
#define REQUEST_TIME 5 /* s, to receive a request */

pthread_mutex_t web_lock = PTHREAD_MUTEX_INITIALIZER;
struct web web;

static int web_port;
static bool web_everyone;
static char page_dir[PATH_MAX];

/*
 * Spectrum
 */

static int spectrum_samples;
static int spectrum_blocks;

/* Power spectra of the last blocks of 5.12 ms, for spectrum_snr(). */
#define BLOCKS_KEPT 400
static float blocks[BLOCKS_KEPT][SPECTRUM];
static unsigned int block_at;

static float noise = NAN; /* see spectrum_noise() */

/* Return: noise within a width of 1 Hz, dB, NAN if it is not known yet. */
float spectrum_noise(void)
{
	return noise;
}

/* Discard all samples and spectra, after tuning. */
void spectrum_reset(void)
{
	noise = NAN;
	spectrum_samples = 0;
	spectrum_blocks = 0;
	memset(blocks, 0, sizeof(blocks));
}

static int reverse_bits(int v)
{
	int bit, r = 0;

	for (bit = 1; bit < SPECTRUM; bit <<= 1, v >>= 1)
		r = r << 1 | (v & 1);
	return r;
}

/* In-place radix-2 FFT, input in bit-reversed order. */
static void spectrum_fft(float complex x[SPECTRUM])
{
	static float complex turn[SPECTRUM / 2];
	float complex a, b;
	int half, i, j;

	if (!crealf(turn[0])) {
		for (i = 0; i < SPECTRUM / 2; i++)
			turn[i] = cexp(-2 * I * M_PI * i / SPECTRUM);
	}
	for (half = 1; half < SPECTRUM; half *= 2) {
		for (i = 0; i < SPECTRUM; i += 2 * half) {
			for (j = 0; j < half; j++) {
				a = x[i + j];
				b = x[i + j + half] *
				    turn[j * (SPECTRUM / 2 / half)];
				x[i + j] = a + b;
				x[i + j + half] = a - b;
			}
		}
	}
}

static int compare_power(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;

	return (x > y) - (x < y);
}

/**
 * spectrum_snr() - maximum SNR of a signal during the last 2 s
 * @off: offset from the center of the spectrum, kHz
 * @half: half of the signal bandwidth, kHz
 *
 * Return: SNR in dB, noise measured in the same bandwidth. 0: no signal, or not
 * above 0 dB.
 */
int spectrum_snr(double off, double half)
{
	const int from =
		clamp((off - half + 50) * SPECTRUM / 100, 0, SPECTRUM - 1);
	const int to =
		clamp((off + half + 50) * SPECTRUM / 100, from, SPECTRUM - 1);
	float sorted[SPECTRUM], best = 1, noise, sum;
	int b, i;

	for (b = 0; b < BLOCKS_KEPT; b++) {
		memcpy(sorted, blocks[b], sizeof(sorted));
		qsort(sorted, SPECTRUM, sizeof(*sorted), compare_power);
		/* Exponential distribution of noise: median = ln 2 * mean. */
		noise = sorted[SPECTRUM / 2] / .693f;
		if (noise <= 0)
			continue;
		sum = 0;
		for (i = from; i <= to; i++)
			sum += blocks[b][i];
		best = fmaxf(best, sum / (to - from + 1) / noise - 1);
	}
	return lrintf(10 * log10f(best));
}

/**
 * spectrum_feed() - add samples to the spectrum
 * @iq: I/Q samples at 100 kS/s
 * @n: number of samples
 *
 * Updates @web.spec approx. 10 times per second.
 *
 * Context: Takes web_lock.
 */
void spectrum_feed(const int16_t iq[][2], int n)
{
	static float complex x[SPECTRUM];
	static float window[SPECTRUM];
	static float sum[SPECTRUM];
	float a;
	int k, i;

	if (!window[1]) {
		for (i = 0; i < SPECTRUM; i++)
			window[i] = (.5 - .5 * cos(2 * M_PI * i / SPECTRUM)) /
				    (SPECTRUM / 2);
	}

	for (k = 0; k < n; k++) {
		i = spectrum_samples++;
		x[reverse_bits(i)] = (iq[k][0] + I * iq[k][1]) * window[i];
		if (spectrum_samples < SPECTRUM)
			continue;
		spectrum_samples = 0;
		spectrum_fft(x);

		if (!spectrum_blocks)
			memset(sum, 0, sizeof(sum));
		for (i = 0; i < SPECTRUM; i++) {
			/* Ascending frequency, negative ones first. */
			a = cabsf(x[(i + SPECTRUM / 2) % SPECTRUM]);
			blocks[block_at][i] = a * a;
			sum[i] += a * a;
		}
		block_at = (block_at + 1) % BLOCKS_KEPT;
		if (++spectrum_blocks < SPECTRUM_MEAN)
			continue;
		spectrum_blocks = 0;

		pthread_mutex_lock(&web_lock);
		for (i = 0; i < SPECTRUM; i++)
			web.spec[i] =
				10 * log10f(sum[i] / SPECTRUM_MEAN + .000001f);
		pthread_mutex_unlock(&web_lock);

		/*
		 * Most bins contain noise only: take the median. The window
		 * makes them 1.5 times as wide.
		 */
		qsort(sum, SPECTRUM, sizeof(*sum), compare_power);
		noise = 10 * log10f(sum[SPECTRUM / 2] / SPECTRUM_MEAN + 1e-6f) -
			10 * log10f(1.5f * FS / SPECTRUM);
	}
}

/*
 * Responses
 */

/* Send the header. @extra: further lines. Return: false on error. */
static bool answer_head(int fd, const char *status, const char *type,
			unsigned long long n, const char *extra)
{
	char buf[600];
	struct text h = { .buf = buf, .size = sizeof(buf) };

	text_add(&h, "HTTP/1.1 %s\r\n", status);
	text_add(&h, "Content-Type: %s\r\n", type);
	text_add(&h, "Content-Length: %llu\r\n", n);
	text_add(&h, "%s", extra);
	text_add(&h, "Cache-Control: no-store\r\n");
	text_add(&h, "Connection: close\r\n");
	text_add(&h, "X-Content-Type-Options: nosniff\r\n");
	text_add(&h, "Content-Security-Policy: ");
	text_add(&h, "default-src 'self' 'unsafe-inline'; img-src data:; ");
	text_add(&h, "frame-ancestors 'none'\r\n\r\n");
	return net_send(fd, buf, h.len) == (int)h.len;
}

static bool send_all(int fd, const char *body, size_t n)
{
	int sent;

	while (n) {
		sent = net_send(fd, body, n);
		if (sent <= 0)
			return false;
		body += sent;
		n -= sent;
	}
	return true;
}

static void answer(int fd, const char *status, const char *type,
		   const char *body, size_t n)
{
	if (answer_head(fd, status, type, n, ""))
		send_all(fd, body, n);
}

static void answer_text(int fd, const char *status)
{
	answer(fd, status, "text/plain", status, strlen(status));
}

static void answer_json(int fd, const struct text *t)
{
	answer(fd, "200 OK", "application/json", t->buf, t->len);
}

/* Allocate a response buffer. On failure, sends error 500, returns false. */
static bool text_alloc(int fd, struct text *t, size_t size)
{
	t->buf = malloc(size);
	t->size = size;
	t->len = 0;
	if (!t->buf)
		answer_text(fd, "500 out of memory");
	return t->buf;
}

static struct web *web_copy(void)
{
	struct web *w = malloc(sizeof(*w));

	if (w) {
		pthread_mutex_lock(&web_lock);
		*w = web;
		pthread_mutex_unlock(&web_lock);
	}
	return w;
}

static void settings_json(const struct settings *s, struct text *t)
{
	text_add(t, "\"khz\":%.3f,\"mode\":\"%s\",\"gain\":%d,\"vol\":%d",
		 s->khz, mode_names[s->mode], s->gain, s->vol);
	text_add(t, ",\"sql\":%d,\"mute\":%d,\"width\":%d,\"offset\":%d",
		 s->sql, s->mute, s->width, s->offset);
	text_add(t, ",\"hold\":%d,\"dc\":%d,\"job\":%d,\"scan\":%d", s->hold,
		 s->dc, s->job, s->scan);
	text_add(t, ",\"from\":%d,\"to\":%d", s->from, s->to);
	text_add(t, ",\"speaker\":%d,\"ppm\":%d", s->speaker, s->ppm);
	text_add(t, ",\"wmin\":%d,\"wmax\":%d", width_limits[s->mode].min,
		 width_limits[s->mode].max);
}

/* GET /state: settings, status and spectrum. */
static void send_state(int fd)
{
	const struct range *r;
	struct text t;
	struct web *w;
	int i;

	if (!text_alloc(fd, &t, SPECTRUM * 9 + 3500))
		return;
	w = web_copy();
	if (!w) {
		answer_text(fd, "500 out of memory");
		goto out;
	}

	text_add(&t, "{");
	settings_json(&w->set, &t);
	text_add(&t, ",\"at\":%d,\"db\":%.1f", netscan_mhz(),
		 isfinite(w->db) ? w->db : -90);
	text_add(&t, ",\"cpu\":%d,\"gaps\":%d,\"lost\":%u", w->cpu, w->gaps,
		 w->lost);
	text_add(&t, ",\"unsent\":%u,\"skipped\":%u", w->unsent, w->skipped);
	text_add(&t, ",\"quiet\":%s", json_bool(w->quiet));
	text_add(&t, ",\"busy\":%.2f,\"behind\":%.2f", w->busy, w->behind);
	text_add(&t, ",\"board\":%s,\"match\":%s", json_bool(w->board),
		 json_bool(w->match));
	text_add(&t, ",\"problem\":\"%s\"", w->board ? "" : w->problem);
	text_add(&t, ",\"rec\":[");
	for (i = 0; i < KEEPS; i++) {
		text_add(&t, "%s{\"on\":%s,\"seconds\":%.1f,\"bytes\":%.0f",
			 i ? "," : "", json_bool(w->keep[i].on),
			 w->keep[i].seconds, w->keep[i].bytes);
		text_add(&t, ",\"name\":\"%s\",\"problem\":\"",
			 w->keep[i].name);
		text_add_quoted(&t, w->keep[i].problem);
		text_add(&t, "\"}");
	}
	text_add(&t, "]");
	text_add(&t, ",\"parked\":%s,\"port\":\"", json_bool(w->parked));
	text_add_quoted(&t, w->port.path);
	text_add(&t, "\",\"id\":\"%s\",\"build\":\"", w->port.id);
	text_add_quoted(&t, w->build);
	text_add(&t, "\",\"version\":\"%s\"", VERSION);
	text_add(&t, ",\"antennas\":%s,\"antenna\":%d,\"chosen\":%s",
		 json_bool(w->antennas), w->set.antenna,
		 json_bool(w->antenna_set));
	text_add(&t, ",\"center\":%.3f", w->center);
	text_add(&t, ",\"deaf\":\"%s\"",
		 w->sound_problem ? w->sound_problem : "");
	text_add(&t, ",\"silent\":%s,\"tcp\":%d", json_bool(w->silent), w->tcp);
	text_add(&t, ",\"pieces\":%u,\"gained\":%d", w->pieces, w->gain_used);
	text_add(&t, ",\"sweeps\":%u,\"hop\":%d", w->sweeps, w->hop + HOP / 2);
	text_add(&t, ",\"ranges\":[");
	for (i = 0; i < RANGES; i++) {
		r = &ranges[i];
		text_add(&t, "%s[%d,%d,%d,%d]", i ? "," : "", r->min, r->max,
			 r->proven, r->n);
	}
	text_add(&t, "],\"spec\":[");
	for (i = 0; i < SPECTRUM; i++)
		text_add(&t, "%s%.1f", i ? "," : "",
			 isfinite(w->spec[i]) ? w->spec[i] : -60);
	text_add(&t, "]}");
	answer_json(fd, &t);
out:
	free(w);
	free(t.buf);
}

/* Levels of a narrow span, with its center and bin width in kHz. */
static void add_zoom(struct text *t, const struct web *w)
{
	int i;

	text_add(t, "{\"n\":%u,\"parts\":[],\"zoom\":[%.3f,%.7f],\"level\":[",
		 w->sweeps, w->zoomed, zoom_bin_khz(w->set.fine));
	for (i = 0; i < ZOOM_LEVELS; i++)
		text_add(t, "%s%d", i ? "," : "", w->wide[i]);
	text_add(t, "]}");
}

/*
 * GET /sweep: levels in units of 0.5 dB, 256 per 20 MHz, all parts
 * concatenated, or the levels of a narrow span.
 */
static void send_sweep(int fd)
{
	const char *comma = "";
	int r, a, b, i, end;
	int first = 0; /* index of the first hop of the range */
	struct text t;
	struct web *w;

	if (!text_alloc(fd, &t, sizeof(w->wide) * 4 + 400))
		return;
	w = web_copy();
	if (!w) {
		answer_text(fd, "500 out of memory");
		goto out;
	}

	if (w->set.zoom) {
		add_zoom(&t, w);
		answer_json(fd, &t);
		goto out;
	}
	text_add(&t, "{\"n\":%u,\"parts\":[", w->sweeps);
	for (r = 0; r < RANGES; r++) {
		if (!sweep_part(r, w->set.from, w->set.to, &a, &b))
			continue;
		text_add(&t, "%s[%d,%d]", comma, a, b);
		comma = ",";
	}
	text_add(&t, "],\"level\":[");
	comma = "";
	for (r = 0; r < RANGES; first += ranges[r++].hops) {
		if (!sweep_part(r, w->set.from, w->set.to, &a, &b))
			continue;
		i = (first + (a - ranges[r].min) / HOP) * HOP_LEVELS;
		end = i + (b - a) / HOP * HOP_LEVELS;
		for (; i < end; i++) {
			text_add(&t, "%s%d", comma, w->wide[i]);
			comma = ",";
		}
	}
	text_add(&t, "]}");
	answer_json(fd, &t);
out:
	free(w);
	free(t.buf);
}

/* GET /aircraft */
static void send_aircraft(int fd)
{
	struct adsb *a;
	struct text t;

	if (!text_alloc(fd, &t, 80000))
		return;
	pthread_mutex_lock(&web_lock);
	a = adsb_copy();
	pthread_mutex_unlock(&web_lock);
	if (a) {
		adsb_json(a, seconds_now(), &t);
		answer_json(fd, &t);
	} else {
		answer_text(fd, "500 out of memory");
	}
	free(a);
	free(t.buf);
}

/* GET /nets */
static void send_nets(int fd)
{
	struct netscan *n;
	struct text t;

	if (!text_alloc(fd, &t, 200000))
		return;
	pthread_mutex_lock(&web_lock);
	n = netscan_copy();
	pthread_mutex_unlock(&web_lock);
	if (n) {
		netscan_json(n, seconds_now(), &t);
		answer_json(fd, &t);
	} else {
		answer_text(fd, "500 out of memory");
	}
	free(n);
	free(t.buf);
}

/* GET /packets?from=N */
static void send_packets(int fd, const char *args)
{
	struct packet_log *log = malloc(sizeof(*log));
	struct text t = { 0 };
	unsigned int from = 0, count;

	if (!log) {
		answer_text(fd, "500 out of memory");
		return;
	}
	pthread_mutex_lock(&web_lock);
	*log = packet_log;
	pthread_mutex_unlock(&web_lock);
	if (args && !strncmp(args, "from=", 5))
		from = strtoul(args + 5, NULL, 10);
	/* The host program was restarted, packet numbers begin at 0. */
	if (from > log->n)
		from = 0;
	count = log->n - from < PACKETS ? log->n - from : PACKETS;
	if (text_alloc(fd, &t,
		       count * (PACKET_BYTES * 2 + PACKET_TEXT * 2 + 400) +
			       100)) {
		packet_log_json(log, from, &t);
		answer_json(fd, &t);
	}
	free(t.buf);
	free(log);
}

/* Send a file from the directory of the executable. */
static void send_file(int fd, const char *name, const char *type)
{
	char path[PATH_MAX + 32];
	char *buf = NULL;
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", page_dir, name);
	f = fopen(path, "rb");
	if (f)
		buf = malloc(FILE_MAX);
	if (buf)
		answer(fd, "200 OK", type, buf, fread(buf, 1, FILE_MAX, f));
	else
		answer_text(fd, "500 file not found");
	free(buf);
	if (f)
		fclose(f);
}

/*
 * Settings: POST /set?khz=2440000&mode=usb
 */

enum { AS_KHZ, AS_MODE, AS_SWITCH, AS_WHOLE, AS_ROUND, AS_DOWN, AS_UP };

/**
 * struct order - definition of a query parameter
 * @name: parameter name
 * @flag: SET_..., 0: only valid in combination with "scan"
 * @how: AS_..., value format
 * @min: minimum value
 * @max: maximum value
 * @place: offset in struct settings
 */
struct order {
	const char *name;
	unsigned int flag;
	int how;
	double min;
	double max;
	size_t place;
};

#define PLACE(field) offsetof(struct settings, field)

static const struct order orders[] = {
	{ "khz", SET_KHZ, AS_KHZ, 1, DIAL_MAX, PLACE(khz) },
	{ "mode", SET_MODE, AS_MODE, 0, 0, PLACE(mode) },
	{ "gain", SET_GAIN, AS_WHOLE, -1, 79, PLACE(gain) },
	{ "vol", SET_VOL, AS_ROUND, 0, 200, PLACE(vol) },
	{ "sql", SET_SQL, AS_WHOLE, 0, 2, PLACE(sql) },
	{ "mute", SET_MUTE, AS_SWITCH, 0, 1, PLACE(mute) },
	{ "width", SET_WIDTH, AS_ROUND, 50, 40000, PLACE(width) },
	{ "offset", SET_OFFSET, AS_ROUND, -45, 45, PLACE(offset) },
	{ "hold", SET_HOLD, AS_SWITCH, 0, 1, PLACE(hold) },
	{ "dc", SET_DC, AS_SWITCH, 0, 1, PLACE(dc) },
	{ "antenna", SET_ANTENNA, AS_WHOLE, 0, ANTENNAS - 1, PLACE(antenna) },
	{ "ppm", SET_CRYSTAL, AS_ROUND, -20000, 20000, PLACE(ppm) },
	{ "speaker", SET_SPEAKER, AS_SWITCH, 0, 1, PLACE(speaker) },
	{ "job", SET_JOB, AS_WHOLE, 0, JOB_FRAMES, PLACE(job) },
	{ "scan", SET_SCAN, AS_SWITCH, 0, 1, PLACE(scan) },
	{ "from", 0, AS_DOWN, 0, 7400, PLACE(from) },
	{ "to", 0, AS_UP, 0, 7400, PLACE(to) },
	{ "looks", 0, AS_WHOLE, 1, 50, PLACE(looks) },
	{ "zoom", 0, AS_ROUND, 0, DIAL_MAX, PLACE(zoom) },
	{ "fine", 0, AS_SWITCH, 0, 1, PLACE(fine) },
};

/* Parse the value of a parameter. Return: false if it is invalid. */
static bool read_order(const struct order *o, const char *value,
		       struct settings *s)
{
	void *place = (char *)s + o->place;
	int *number = place;
	double v;

	if (o->how == AS_MODE) {
		*number = mode_by_name(value);
		return *number < MODES;
	}
	if (o->how == AS_SWITCH && strcmp(value, "0") && strcmp(value, "1"))
		return false;
	if (!read_number(value, o->min, o->max, &v))
		return false;

	switch (o->how) {
	case AS_KHZ:
		*(double *)place = v;
		return true;
	case AS_WHOLE:
		*number = v;
		return v == floor(v);
	case AS_ROUND:
		*number = lround(v);
		return true;
	case AS_UP:
		*number = ceil(v);
		return true;
	default:
		*number = v;
		return true;
	}
}

static const struct order *find_order(const char *name)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(orders); i++) {
		if (!strcmp(name, orders[i].name))
			return &orders[i];
	}
	return NULL;
}

/* Return: true if a tuning range overlaps with @from to @to, MHz. */
static bool can_sweep(int from, int to)
{
	int r, a, b;

	for (r = 0; r < RANGES; r++) {
		if (sweep_part(r, from, to, &a, &b))
			return true;
	}
	return false;
}

/* Check and complete combinations. Return: false if they conflict. */
static bool check_orders(struct settings *s, unsigned int *changed)
{
	/*
	 * JOB_AIR cannot be combined with other jobs. Neither can JOB_FRAMES,
	 * which is the maximum accepted by read_order().
	 */
	if (s->job > JOB_AIR && s->job & JOB_AIR)
		return false;
	if (s->job) {
		if (s->scan)
			return false;
		if (s->job == JOB_AIR) {
			s->khz = ADSB_KHZ;
			*changed |= SET_KHZ;
		}
		*changed |= SET_SCAN;
	}
	return !s->scan || can_sweep(s->from, s->to);
}

/* Store the settings in @web for the main loop. */
static void place_orders(const struct settings *s, unsigned int changed)
{
	struct settings *to = &web.set;
	const struct order *o;
	size_t i;

	/* Tuning ends a sweep, tuning and sweeps end a job. */
	if (changed & SET_KHZ)
		changed |= SET_SCAN;
	if (changed & SET_SCAN)
		changed |= SET_JOB;

	pthread_mutex_lock(&web_lock);
	for (i = 0; i < ARRAY_SIZE(orders); i++) {
		o = &orders[i];
		if (o->how == AS_KHZ || !(changed & o->flag))
			continue;
		memcpy((char *)to + o->place, (const char *)s + o->place,
		       sizeof(int));
	}
	if (changed & SET_KHZ)
		to->khz = s->khz;
	if (s->scan) {
		to->from = s->from;
		to->to = s->to;
		to->looks = s->looks;
		to->zoom = s->zoom;
		to->fine = s->fine;
	}
	/* A new mode resets the width: discard a pending one. */
	if (changed & SET_MODE && !(changed & SET_WIDTH))
		web.changed &= ~SET_WIDTH;
	web.changed |= changed;
	pthread_mutex_unlock(&web_lock);
}

/**
 * take_orders() - parse and store the settings of a query string
 * @args: query string without the question mark, modified by the parser
 *
 * Settings are stored only if all parameters are valid.
 *
 * Return: false if a parameter is invalid.
 */
static bool take_orders(char *args)
{
	struct settings s = { .looks = 6 };
	const struct order *o;
	unsigned int changed = 0;
	char *save = NULL;
	char *name, *value;

	for (name = strtok_r(args, "&", &save); name;
	     name = strtok_r(NULL, "&", &save)) {
		value = strchr(name, '=');
		if (!value)
			return false;
		*value++ = 0;
		o = find_order(name);
		if (!o || !read_order(o, value, &s))
			return false;
		changed |= o->flag;
	}
	if (!check_orders(&s, &changed))
		return false;
	place_orders(&s, changed);
	return true;
}

/*
 * Requests
 */

/**
 * header_is() - check the value of a request header
 * @h: the request
 * @name: header name
 * @want: expected value, compared case insensitively
 *
 * Return: true if the header occurs exactly once and has this value.
 */
static bool header_is(const char *h, const char *name, const char *want)
{
	const size_t name_len = strlen(name);
	const size_t want_len = strlen(want);
	const char *value;
	int found = 0;

	for (h = strstr(h, "\r\n"); h; h = strstr(h, "\r\n")) {
		h += 2;
		if (strncasecmp(h, name, name_len) || h[name_len] != ':')
			continue;
		value = h + name_len + 1;
		while (*value == ' ')
			value++;
		if (strncasecmp(value, want, want_len) ||
		    value[want_len] != '\r')
			return false;
		found++;
	}
	return found == 1;
}

static bool host_is(const char *request, const char *host)
{
	char want[300];

	snprintf(want, sizeof(want), "%s:%d", host, web_port);
	if (header_is(request, "Host", want))
		return true;
	/* Browsers omit the default port. */
	return web_port == 80 && header_is(request, "Host", host);
}

/* Return: true if Host is the local address of @fd or HOSTNAME.local. */
static bool host_is_own(int fd, const char *request)
{
	char ip[INET_ADDRSTRLEN], name[256] = "", local[270];
	struct sockaddr_in me;
	socklen_t len = sizeof(me);

	if (!getsockname(fd, (struct sockaddr *)&me, &len) &&
	    inet_ntop(AF_INET, &me.sin_addr, ip, sizeof(ip)) &&
	    host_is(request, ip))
		return true;

	gethostname(name, sizeof(name) - 1);
	name[strcspn(name, ".")] = 0;
	if (!*name)
		return false;
	snprintf(local, sizeof(local), "%s.local", name);
	return host_is(request, local);
}

/* Prevents DNS rebinding: foreign host names can resolve to this host. */
static bool host_ok(int fd, const char *request)
{
	if (host_is(request, "localhost") || host_is(request, "127.0.0.1"))
		return true;
	return web_everyone && host_is_own(fd, request);
}

/* GET /boards: the ports with a board, whether in use or not. */
static void send_boards(int fd)
{
	struct serial_port list[PORTS_MAX];
	char used[SERIAL_PATH] = "";
	struct text t;
	int i, n;

	if (!text_alloc(fd, &t, sizeof(list) * 2 + 1000))
		return;
	pthread_mutex_lock(&web_lock);
	if (web.board)
		memcpy(used, web.port.path, sizeof(used));
	pthread_mutex_unlock(&web_lock);
	n = serial_list(board.search, list, PORTS_MAX);

	text_add(&t, "{\"boards\":[");
	for (i = 0; i < n; i++) {
		text_add(&t, "%s{\"port\":\"", i ? "," : "");
		text_add_quoted(&t, list[i].path);
		text_add(&t, "\",\"id\":\"%s\",\"used\":%s}", list[i].id,
			 json_bool(!strcmp(list[i].path, used)));
	}
	text_add(&t, "]}");
	answer_json(fd, &t);
	free(t.buf);
}

/* Replace %XX in a query parameter. Return: false if it is invalid. */
static bool unescape(char *s)
{
	char *to = s;
	int v, n;

	for (; *s; s++) {
		if (*s != '%') {
			*to++ = *s;
			continue;
		}
		n = 0;
		if (sscanf(s + 1, "%2x%n", (unsigned int *)&v, &n) != 1 ||
		    n != 2 || v < ' ')
			return false;
		*to++ = v;
		s += 2;
	}
	*to = 0;
	return true;
}

/**
 * take_link() - POST /link: connect or disconnect
 * @args: "on=0": disconnect, "on=1": connect to any board, "port=PORT": connect
 *	to this one
 *
 * Only ports of the list are accepted, no other file can be opened.
 *
 * Return: false if the parameter is invalid.
 */
static bool take_link(char *args)
{
	struct serial_port list[PORTS_MAX];
	const bool off = !strcmp(args, "on=0");
	char port[SERIAL_PATH] = "";
	int i, n;

	if (!strncmp(args, "port=", 5)) {
		if (!unescape(args + 5))
			return false;
		n = serial_list(board.search, list, PORTS_MAX);
		for (i = 0; i < n && !*port; i++) {
			if (!strcmp(list[i].path, args + 5))
				memcpy(port, list[i].path, sizeof(port));
		}
		if (!*port)
			return false;
	} else if (!off && strcmp(args, "on=1")) {
		return false;
	}
	pthread_mutex_lock(&web_lock);
	web.link = off ? LINK_OFF : LINK_ON;
	memcpy(web.want, port, sizeof(web.want));
	board_cancel = true;
	pthread_mutex_unlock(&web_lock);
	return true;
}

/* Only names as given by keep_start(): nothing else can be read. */
static bool is_recording(const char *name)
{
	const char *end = strrchr(name, '.');

	return (!strncmp(name, "iq-", 3) || !strncmp(name, "sound-", 6)) &&
	       name[strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
				 "abcdefghijklmnopqrstuvwxyz0123456789.-")] ==
		       0 &&
	       !strstr(name, "..") && end && strlen(name) < 80 &&
	       (!strcmp(end, ".sigmf") || !strcmp(end, ".wav"));
}

static bool recording_size(const char *name, unsigned long long *size)
{
	char dir[FOLDER_MAX], path[FOLDER_MAX + 120];
	struct stat st;

	folder_get(dir);
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (stat(path, &st) || !S_ISREG(st.st_mode))
		return false;
	*size = st.st_size;
	return true;
}

/*
 * Sound for the browser: the last seconds, without volume and mute.
 */
#define SOUND_RING 131072 /* samples, a power of two: 2.7 s */
#define SOUND_PIECE (AUDIO / 10)
#define SOUND_MAX (AUDIO / 2)

static pthread_mutex_t sound_lock = PTHREAD_MUTEX_INITIALIZER;
static int16_t sound_ring[SOUND_RING];
static uint32_t sound_head; /* samples since the start */

/* Called by the main loop. */
void web_sound(const int16_t *data, int n)
{
	int i;

	pthread_mutex_lock(&sound_lock);
	for (i = 0; i < n; i++)
		sound_ring[sound_head++ % SOUND_RING] = data[i];
	pthread_mutex_unlock(&sound_lock);
}

/**
 * send_sound() - GET /sound?from=N: samples from number N on
 * @fd: connection
 * @args: from=N, without it: from now on
 *
 * Waits for a piece of 0.1 s, but not longer than 0.5 s. The browser then needs
 * no timer, which it slows down in the background.
 *
 * The reply is the number of the first sample, 32 bits, then the samples, 16
 * bits each, little endian. At most the last 0.5 s.
 */
static void send_sound(int fd, const char *args)
{
	static const int part = SOUND_MAX;
	const double end = seconds_now() + .5;
	int16_t *out = malloc((part + 2) * sizeof(*out));
	uint32_t from, n = 0, i;
	bool ready = false;

	if (!out) {
		answer_text(fd, "500 out of memory");
		return;
	}
	pthread_mutex_lock(&sound_lock);
	from = sound_head;
	pthread_mutex_unlock(&sound_lock);
	if (args && !strncmp(args, "from=", 5))
		from = strtoul(args + 5, NULL, 10);
	while (!ready) {
		pthread_mutex_lock(&sound_lock);
		n = sound_head - from;
		ready = n >= SOUND_PIECE || seconds_now() > end;
		if (ready) {
			/* Too old, or from before the program was started. */
			if (n > SOUND_MAX) {
				n = sound_head < SOUND_PIECE ? 0 : SOUND_PIECE;
				from = sound_head - n;
			}
			for (i = 0; i < n; i++)
				out[2 + i] = sound_ring[(from + i) % SOUND_RING];
		}
		pthread_mutex_unlock(&sound_lock);
		if (!ready)
			usleep(5000);
	}
	out[0] = from & 0xffff;
	out[1] = from >> 16;
	answer(fd, "200 OK", "application/octet-stream", (const char *)out,
	       (2 + n) * sizeof(*out));
	free(out);
}

/* Return: true if the browser runs on this computer. */
static bool is_local(int fd)
{
	struct sockaddr_in peer;
	socklen_t len = sizeof(peer);

	return !getpeername(fd, (struct sockaddr *)&peer, &len) &&
	       ntohl(peer.sin_addr.s_addr) >> 24 == 127;
}

/**
 * take_folder() - POST /folder?path=PATH: choose the folder of the recordings
 * @fd: connection, for the answer
 * @args: path= and the absolute path, escaped. Empty: the default
 *
 * Only from this computer: with -A, others could write to any folder. The names
 * of the files are always given by the program.
 */
static void take_folder(int fd, char *args)
{
	char why[300];
	bool busy = false;
	int i;

	if (!is_local(fd)) {
		answer_text(fd, "403 Forbidden");
		return;
	}
	if (!args || strncmp(args, "path=", 5) || !unescape(args + 5)) {
		answer_text(fd, "400 Bad Request");
		return;
	}
	pthread_mutex_lock(&web_lock);
	for (i = 0; i < KEEPS; i++)
		busy |= web.keep[i].on || web.record[i];
	pthread_mutex_unlock(&web_lock);
	if (busy)
		snprintf(why, sizeof(why), "Stop the recording first.");
	else if (folder_set(args + 5, why, sizeof(why)))
		*why = 0;
	if (*why)
		answer(fd, "400 Bad Request", "text/plain", why, strlen(why));
	else
		answer_text(fd, "200 OK");
}

/* GET /recordings: the folder and its files. */
static void send_recordings(int fd)
{
	char folder[FOLDER_MAX];
	unsigned long long size;
	const char *comma = "";
	struct dirent *e;
	bool is_standard;
	struct text t;
	DIR *dir;

	if (!text_alloc(fd, &t, 200000))
		return;
	is_standard = folder_shown(folder);
	text_add(&t, "{\"folder\":\"");
	text_add_quoted(&t, folder);
	text_add(&t, "\",\"standard\":%s,\"local\":%s,\"files\":[",
		 json_bool(is_standard), json_bool(is_local(fd)));
	folder_get(folder);
	dir = opendir(folder);
	while (dir && (e = readdir(dir)) && t.len < t.size - 1000) {
		if (!is_recording(e->d_name) ||
		    !recording_size(e->d_name, &size))
			continue;
		text_add(&t, "%s{\"name\":\"%s\",\"bytes\":%llu}", comma,
			 e->d_name, size);
		comma = ",";
	}
	if (dir)
		closedir(dir);
	text_add(&t, "]}");
	answer_json(fd, &t);
	free(t.buf);
}

/* GET /recording?NAME: download. */
static void send_recording(int fd, const char *name)
{
	char dir[FOLDER_MAX], path[FOLDER_MAX + 120], extra[200], buf[65536];
	unsigned long long size;
	size_t n;
	FILE *f;

	if (!name || !is_recording(name) || !recording_size(name, &size)) {
		answer_text(fd, "404 Not Found");
		return;
	}
	folder_get(dir);
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "rb");
	if (!f) {
		answer_text(fd, "404 Not Found");
		return;
	}
	snprintf(extra, sizeof(extra),
		 "Content-Disposition: attachment; filename=\"%s\"\r\n", name);
	if (answer_head(fd, "200 OK", "application/octet-stream", size,
			extra)) {
		/* The file can grow in the meantime: send @size bytes. */
		while (size) {
			n = fread(buf, 1,
				  size < sizeof(buf) ? size : sizeof(buf), f);
			if (!n || !send_all(fd, buf, n))
				break;
			size -= n;
		}
	}
	fclose(f);
}

/* POST /record?sound=1, sound=0, iq=1 or iq=0. */
static bool take_record(const char *args)
{
	const char *const names[KEEPS] = { "sound=", "iq=" };
	size_t n;
	int i;

	for (i = 0; i < KEEPS; i++) {
		n = strlen(names[i]);
		if (strncmp(args, names[i], n) ||
		    (strcmp(args + n, "0") && strcmp(args + n, "1")))
			continue;
		pthread_mutex_lock(&web_lock);
		web.record[i] = args[n] == '1' ? RECORD_START : RECORD_STOP;
		pthread_mutex_unlock(&web_lock);
		return true;
	}
	return false;
}

static void answer_get(int fd, const char *path, const char *args)
{
	if (!strcmp(path, "/state"))
		send_state(fd);
	else if (!strcmp(path, "/boards"))
		send_boards(fd);
	else if (!strcmp(path, "/recordings"))
		send_recordings(fd);
	else if (!strcmp(path, "/recording"))
		send_recording(fd, args);
	else if (!strcmp(path, "/sound"))
		send_sound(fd, args);
	else if (!strcmp(path, "/sweep"))
		send_sweep(fd);
	else if (!strcmp(path, "/aircraft"))
		send_aircraft(fd);
	else if (!strcmp(path, "/nets"))
		send_nets(fd);
	else if (!strcmp(path, "/packets"))
		send_packets(fd, args);
	else if (!strcmp(path, "/"))
		send_file(fd, "index.html", "text/html; charset=utf-8");
	else if (!strcmp(path, "/bands.js"))
		send_file(fd, "bands.js", "text/javascript; charset=utf-8");
	else
		answer_text(fd, "404 Not Found");
}

/* @request: complete header, the last line ends with CR LF. */
static void answer_request(int fd, char *request)
{
	const bool get = !strncmp(request, "GET ", 4);
	const bool post = !strncmp(request, "POST ", 5);
	const bool known = host_ok(fd, request);
	const bool ours = header_is(request, "X-Sdr", "1");
	char *path = request + (post ? 5 : 4);
	char *args;

	path[strcspn(path, " \r\n")] = 0;
	args = strchr(path, '?');
	if (args)
		*args++ = 0;

	if (!known) {
		answer_text(fd, "403 Forbidden");
	} else if (!strcmp(path, "/set") || !strcmp(path, "/link") ||
		   !strcmp(path, "/record") || !strcmp(path, "/folder")) {
		const bool folder = !strcmp(path, "/folder");
		const bool good =
			!post || !ours || !args || folder ? false :
			!strcmp(path, "/set")	? take_orders(args) :
			!strcmp(path, "/link")	? take_link(args) :
						  take_record(args);

		if (!post)
			answer_text(fd, "405 Method Not Allowed");
		else if (!ours)
			answer_text(fd, "403 Forbidden");
		else if (folder)
			take_folder(fd, args);
		else if (good)
			answer_text(fd, "200 OK");
		else
			answer_text(fd, "400 Bad Request");
	} else if (!get) {
		answer_text(fd, "405 Method Not Allowed");
	} else {
		answer_get(fd, path, args);
	}
}

static atomic_int clients;

static void *client_thread(void *arg)
{
	const double end_time = seconds_now() + REQUEST_TIME;
	const int fd = (int)(intptr_t)arg;
	char request[8192] = "";
	char *end = NULL;
	size_t n = 0;
	ssize_t got;

	/* The timeout of the socket applies to each part of the request. */
	while (!end && n < sizeof(request) - 1 && seconds_now() < end_time) {
		got = recv(fd, request + n, sizeof(request) - 1 - n, 0);
		if (got <= 0)
			break;
		n += got;
		request[n] = 0;
		end = strstr(request, "\r\n\r\n");
	}
	if (end) {
		end[2] = 0;
		answer_request(fd, request);
	}
	net_close(fd);
	clients--;
	return NULL;
}

static void *listen_thread(void *arg)
{
	const int listener = (int)(intptr_t)arg;
	pthread_attr_t attr;
	pthread_t thread;
	int fd;

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	for (;;) {
		fd = accept(listener, NULL, NULL);
		if (fd < 0) {
			usleep(10000);
			continue;
		}
		if (clients >= CLIENTS_MAX) {
			net_close(fd);
			continue;
		}
		net_timeout(fd, 2);
		clients++;
		if (pthread_create(&thread, &attr, client_thread,
				   (void *)(intptr_t)fd)) {
			net_close(fd);
			clients--;
		}
	}
	return NULL;
}

/* The files of the web page are in the directory of the executable. */
static bool find_page_dir(void)
{
	char me[PATH_MAX] = "";
#ifdef _WIN32
	char *p;

	if (!GetModuleFileNameA(NULL, me, sizeof(me) - 1))
		return false;
	for (p = me; *p; p++) {
		if (*p == '\\')
			*p = '/';
	}
	memcpy(page_dir, me, sizeof(me));
#else
#ifdef __APPLE__
	uint32_t n = sizeof(me);

	if (_NSGetExecutablePath(me, &n))
		return false;
#else
	if (readlink("/proc/self/exe", me, sizeof(me) - 1) < 0)
		return false;
#endif
	if (!realpath(me, page_dir))
		return false;
#endif /* _WIN32 */
	*strrchr(page_dir, '/') = 0;
	return true;
}

/* Return: folder of the program, "." if it cannot be found. */
const char *web_program_dir(void)
{
	return find_page_dir() ? page_dir : ".";
}

/**
 * web_start() - start the web server in a separate thread
 * @port: TCP port, default 8073
 * @everyone: accept connections from the network, without a password
 *
 * Return: false on error.
 */
bool web_start(int port, bool everyone)
{
	pthread_t thread;
	int fd;

	web_port = port;
	web_everyone = everyone;
	if (!find_page_dir()) {
		fputs("cannot locate the web page files\n", stderr);
		return false;
	}
	if (!net_start()) {
		fputs("web page: no network\n", stderr);
		return false;
	}
	folder_init(page_dir);
	fd = listen_on(port, everyone, 32);
	if (fd < 0)
		return false;
	if (pthread_create(&thread, NULL, listen_thread,
			   (void *)(intptr_t)fd)) {
		fputs("web page: cannot create thread\n", stderr);
		net_close(fd);
		return false;
	}
	return true;
}
