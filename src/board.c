// SPDX-License-Identifier: GPL-3.0-only
/*
 * Interface to the board: tuning, sweeps and the sample stream over USB.
 *
 * Commands are lines of text, replies are binary frames that begin with four
 * characters. See README.md for the protocol.
 */
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "adsb.h"
#include "board.h"
#include "decoders.h"
#include "demod.h"
#include "netscan.h"
#include "remote_id.h"
#include "rtl_tcp.h"
#include "serial.h"
#include "web.h"
#include "wifi.h"

#define PLL_STEP 5 /* kHz */
#define REACH 47. /* usable bandwidth to each side, kHz */
#define SETTLE 100 /* frames after tuning, 120 ms */

/* Fixed gain for operations without automatic gain control. */
#define SWEEP_GAIN 45
#define FRAMES_GAIN 60

#define VERSION_WAIT .5 /* s, then the request is repeated */
#define VERSION_TRIES 5 /* opening the port can restart the board */
#define HEALTH "XW_HEALTH {" /* start of the reply to XW_HEALTH? */
#define CUT_WAIT 1. /* s after a command, see is_cut() */

struct board board = { .fd = -1, .offset = 25, .dc_off = true };
struct sweep sweep = { .from = 363, .to = 2934, .looks = 6, .mhz = 363 };

atomic_bool board_cancel;

/* Last tuning sent, PLL in kHz * 2 + divider bit. 0: must be sent again. */
static long last_tuning;
static int last_gain;

static bool mirrored; /* the received spectrum is inverted */
static int last_hop; /* MHz, last section of a sweep */
static long zoom_pll; /* kHz, of the requested segment */
static bool zoom_mirrored;
static int dc_samples; /* samples since tuning */

static int wifi_mhz; /* first 5 GHz channel to search for frames, or 0 */

/* Received bytes that are not processed yet. */
static uint8_t in[1 << 17];
static size_t in_len;

static double commanded; /* time of the last command */
static size_t heard; /* bytes received since the port was opened */

/*
 * Commands
 */

/* Return: true if all bytes were written. */
static bool board_send(const char *s, size_t n)
{
	commanded = seconds_now();
	return serial_write(board.fd, s, n);
}

static bool __printf(1, 2) board_command(const char *fmt, ...)
{
	char s[80];
	va_list args;
	int n;

	va_start(args, fmt);
	n = vsnprintf(s, sizeof(s), fmt, args);
	va_end(args);
	return board_send(s, n);
}

/* Stop the current operation. Any byte does, X does not start another one. */
void board_stop(void)
{
	board_send("\nX\n", 3);
}

/* Check the limits of the tuned frequency. Gaps between ranges are allowed. */
bool in_range(double khz)
{
	return khz >= 1 && khz <= DIAL_MAX;
}

static int range_of(double khz)
{
	int r;

	for (r = 0; r < RANGES; r++) {
		if (khz >= ranges[r].min * 1e3 && khz <= ranges[r].max * 1e3)
			return r;
	}
	return -1;
}

/* Maximum distance from the center, kHz, at which the channel filter fits. */
static double usable_reach(void)
{
	double half = demod.width / 2;

	if (demod.mode == USB || demod.mode == LSB)
		half = demod.width + 300;
	return REACH - half / 1e3;
}

/* Check whether the LO can remain unchanged. */
static bool may_stay(const struct range *r, double khz, double reach)
{
	return board.hold && last_tuning && !rtl_connected &&
	       last_tuning % 2 == r->divider && mirrored == (r->n < 0) &&
	       fabs(khz - board.center) <= reach;
}

/* Return: age of the oldest samples that are not processed yet, s. */
double board_behind(void)
{
	return (double)serial_waiting(board.fd) / sizeof(struct frame) * FRAME /
	       FS;
}

/* Discard what is waiting, to continue with the present. */
void board_skip(void)
{
	serial_discard(board.fd);
	in_len = 0;
}

/* Discard all state that depends on the previous frequency. */
static void forget_samples(void)
{
	spectrum_reset();
	board_restart_dc();
	decoders_reset();
	board.settling = SETTLE;
}

/**
 * board_tune() - tune to a frequency and start the sample stream
 * @khz: frequency, kHz
 * @gain: gain index, 0 to 79, -1: automatic gain control of the firmware
 *
 * The LO is set in steps of approx. 5 kHz, the demodulator corrects the
 * remainder. The LO is n/6 of the PLL frequency, see tuning.h. For negative n,
 * the wanted signal is below the LO instead of above it.
 */
void board_tune(double khz, int gain)
{
	const struct range *range;
	double reach, middle, side;
	long pll, tuning;
	int r, n;

	/* The crystal correction can move the frequency out of a range. */
	r = range_of(khz);
	if (r < 0)
		r = range_of(khz + 1);
	if (r < 0)
		r = range_of(khz - 1);
	board.silent = r < 0;
	if (board.silent) {
		/* Use a valid frequency to keep the stream running. */
		r = 0;
		khz = 446000;
	}
	range = &ranges[r];
	n = abs(range->n);
	side = range->n > 0 ? IF_KHZ : -IF_KHZ;

	reach = usable_reach();
	if (may_stay(range, khz, reach))
		middle = board.center;
	else if (rtl_connected || board.silent)
		middle = khz;
	else
		middle = khz + clamp(board.offset, -reach, reach);

	pll = lround(round((middle - side) / PLL_STEP) * PLL_STEP * 6 / n);
	if (pll < PLL_MIN)
		pll = PLL_MIN;
	if (pll > PLL_MAX)
		pll = PLL_MAX;
	mirrored = range->n < 0;
	board.center = pll * n / 6. + side;
	demod.turn = (khz - board.center) * 1e3 / FS;

	tuning = pll * 2 + range->divider;
	if (tuning == last_tuning && gain == last_gain)
		return;
	/* What is waiting was received on the previous frequency. */
	board_skip();
	if (!board_command("\nT %ld %d %d\n", pll, range->divider, gain))
		return;
	last_tuning = tuning;
	last_gain = gain;
	forget_samples();
}

/* Force the next board_tune() to send the tuning. The LO may move then. */
void board_retune(void)
{
	last_tuning = 0;
}

/* Return: true if the board streams samples of a known frequency. */
bool board_tuned(void)
{
	return last_tuning != 0;
}

/* Return: true if the antenna can be selected. */
bool board_has_antennas(void)
{
	return board.features & FEATURE_ANTENNA || board.antenna_force;
}

/* Use @board.antenna. Ends the current operation. */
void board_select_antenna(void)
{
	if (!board_has_antennas())
		return;
	board_command("\nB %d\n", board.antenna);
	board_retune();
}

/* 1090 MHz is received through the LO ratio 3/6, with the LO above it. */
static void adsb_start(int gain)
{
	/* A lower gain is not sufficient for reception. */
	if (gain >= 0 && gain < 40)
		gain = 40;
	board_command("\nA %d 1 %d\n", (ADSB_KHZ + IF_KHZ) * 6 / 3, gain);
	board_retune();
}

/* Request one raw capture. The next one is requested on its arrival. */
static void frames_next(void)
{
	board_send("R80\n", 4);
}

/*
 * 802.11 frames. At 2.4 GHz, they are received by the decoder of the chip. At
 * 5 GHz, raw captures are requested, with an LO ratio of 11/6 and the low-pass
 * set to code 10, wider than for the sample stream (48).
 */
static void frames_start(double khz, int gain)
{
	const int chip_mhz = wifi_channel_mhz(khz);

	board.pieces = 0;
	board_retune();
	wifi_mhz = chip_mhz ? 0 : wifi_first_mhz(khz);
	if (chip_mhz) {
		board_command("\nL %d,%d,0\n", chip_mhz, chip_mhz * 1000);
		return;
	}
	board_command("\nN %ld 1 %d\n", lround(wifi_lo_khz(wifi_mhz) * 6 / 11.),
		      gain < 0 ? FRAMES_GAIN : gain);
	board_command("I 67 1 4 a\nI 67 1 5 a\n");
	frames_next();
}

/* Send the next command of a network scan. */
void job_next(void)
{
	char s[900];
	struct text cmd = { .buf = s, .size = sizeof(s) };

	netscan_command(board.job, seconds_now(), &cmd);
	board_send(s, cmd.len);
	board_retune();
}

/* Start the operation in @board.job. @khz: tuned frequency */
void job_start(double khz, int gain)
{
	if (board.job == JOB_AIR) {
		adsb_start(gain);
	} else if (board.job == JOB_FRAMES) {
		frames_start(khz, gain);
	} else if (board.job) {
		netscan_restart();
		job_next();
	}
}

/*
 * Sweeps
 */

/**
 * sweep_part() - determine the sections of a range required for a sweep
 * @range: index of the range
 * @from: start of the sweep, MHz
 * @to: end of the sweep, MHz
 * @a: start of the first section, MHz
 * @b: end of the last section, MHz
 *
 * Uses the minimum number of sections, centered on the sweep. A span of up to
 * HOP is thus measured in one section, without a boundary.
 *
 * Return: false if the sweep does not overlap the range.
 */
bool sweep_part(int range, int from, int to, int *a, int *b)
{
	const int min = ranges[range].min, max = ranges[range].max;
	int width;

	if (from < min)
		from = min;
	if (to > max)
		to = max;
	if (from >= to)
		return false;
	width = (to - from + HOP - 1) / HOP * HOP;
	*a = from - (width - (to - from)) / 2;
	/* Stay within the range if it is wide enough. */
	if (*a + width > max)
		*a = max - width;
	if (*a < min)
		*a = min;
	*b = *a + width;
	return true;
}

/* Bin width, kHz: sample rate / 16 (decimation) / 1024 (FFT length). */
double zoom_bin_khz(bool fine)
{
	return (fine ? 16000 : 80000) / 16. / 1024;
}

/*
 * Request a narrow segment. The firmware expects its center at 1/4 of the
 * sample rate from the LO.
 */
static void zoom_start(int gain, double ppm)
{
	const double khz = sweep.zoom * (1 - ppm / 1e6);
	const double beside = sweep.fine ? 4000 : 20000;
	const struct range *range;
	long pll[2]; /* LO below and above, reversed for n < 0 */
	double side;
	int looks = sweep.looks;
	char s[80];
	int r, n;

	r = range_of(sweep.zoom);
	if (r < 0)
		return;
	range = &ranges[r];
	n = abs(range->n);
	side = range->n > 0 ? beside : -beside;
	zoom_mirrored = range->n < 0;

	pll[0] = lround(round((khz - side) / PLL_STEP) * PLL_STEP * 6 / n);
	sweep.center = pll[0] * n / 6. + side;
	pll[1] = lround((sweep.center + side) * 6 / n);
	if (pll[0] < PLL_MIN || pll[0] > PLL_MAX)
		pll[0] = 0;
	/* 5/6 and 6/6 are the strongest ratios, one LO setting is enough. */
	if (pll[0] && (n == 5 || n == 6))
		pll[1] = 0;
	if (pll[1] < PLL_MIN || pll[1] > PLL_MAX)
		pll[1] = 0;
	if (pll[0] && pll[1]) {
		looks = (looks + 1) / 2;
		pll[1] += lround(ZOOM_SHIFT * zoom_bin_khz(sweep.fine) * 6 /
				 range->n);
	}
	zoom_pll = pll[0] ? pll[0] : pll[1];
	sweep.mhz = sweep.center / 1e3;
	snprintf(s, sizeof(s), "\nZ %ld %ld %d %d %d %d\n", pll[0], pll[1],
		 range->divider, gain, looks, sweep.fine);
	board_send(s, strlen(s));
	board_retune();
}

/**
 * sweep_start() - request the sweep described by @sweep
 * @gain: gain index, 0 to 79, -1: SWEEP_GAIN
 * @ppm: crystal correction, used for narrow segments only
 */
void sweep_start(int gain, double ppm)
{
	char s[200];
	struct text cmd = { .buf = s, .size = sizeof(s) };
	int r, a, b;

	/* Levels are only comparable at a fixed gain. */
	if (gain < 0)
		gain = SWEEP_GAIN;
	memset(sweep.level, 0, sizeof(sweep.level));
	if (sweep.zoom) {
		zoom_start(gain, ppm);
		return;
	}
	text_add(&cmd, "\nS %d %d", gain, sweep.looks);
	for (r = 0; r < RANGES; r++) {
		if (!sweep_part(r, sweep.from, sweep.to, &a, &b))
			continue;
		text_add(&cmd, " %d-%d", a, b);
		last_hop = b - HOP;
	}
	text_add(&cmd, "\n");

	board_send(s, cmd.len);
	board_retune();
}

/* Mean rise of bins @from to @to, compared to the previous sweep, 0.5 dB. */
static int rise(const uint8_t *now, const uint8_t *old, int from, int to)
{
	int i, sum = 0;

	for (i = from; i < to; i++)
		sum += now[i] - old[i];
	return sum / (to - from);
}

/**
 * is_hiccup() - does a section contain a disturbance from the chip itself?
 * @now: its levels
 * @old: levels of the previous sweep
 *
 * Seldom, a section is strong close to the LO, which is its lower edge, and
 * 20 MHz away from it, a quarter of the sample rate. This is the same at every
 * frequency, so that it cannot be received. Cause unknown.
 */
static bool is_hiccup(const uint8_t *now, const uint8_t *old)
{
	const int peak = 224; /* bin 20 MHz from the LO, see sweep_hop() */
	const int top = rise(now, old, peak - 4, peak + 5);

	return old[peak] && top > 24 && rise(now, old, 0, 40) > 20 &&
	       top > rise(now, old, 170, 200) + 8 &&
	       top > rise(now, old, 240, HOP_LEVELS) + 8;
}

/* Store a section. Those that do not match the current sweep are dropped. */
static void take_hop(const struct sweep_frame *h)
{
	static int hiccup = -1; /* section that was left out last */
	int r, a, b, place;
	int first = 0; /* index of the first section of this range */

	if (!sweep.on || sweep.zoom)
		return;
	for (r = 0; r < RANGES; first += ranges[r++].hops) {
		if (!sweep_part(r, sweep.from, sweep.to, &a, &b))
			continue;
		if (h->mhz < a || h->mhz >= b || (h->mhz - a) % HOP)
			continue;
		place = first + (a - ranges[r].min) / HOP + (h->mhz - a) / HOP;
		/* Two in a row are taken for a signal. */
		if (place != hiccup &&
		    is_hiccup(h->level, sweep.level + place * HOP_LEVELS)) {
			hiccup = place;
		} else {
			if (place == hiccup)
				hiccup = -1;
			memcpy(sweep.level + place * HOP_LEVELS, h->level,
			       HOP_LEVELS);
		}
		sweep.mhz = h->mhz;
		if (h->mhz == last_hop)
			sweep.count++;
	}
}

/* Store a narrow segment unless it belongs to an earlier request. */
static void take_piece(const uint8_t *p)
{
	struct zoom_frame z;
	int i;

	memcpy(&z, p, sizeof(z));
	if (!sweep.on || !sweep.zoom || z.pll != zoom_pll ||
	    z.fine != sweep.fine)
		return;
	for (i = 0; i < ZOOM_LEVELS; i++)
		sweep.level[i] =
			z.level[zoom_mirrored ? ZOOM_LEVELS - 1 - i : i];
	sweep.count++;
}

/*
 * The stream
 */

/* Size of the frame that starts at p, 0: no valid magic. */
static size_t frame_size(const uint8_t *p)
{
	uint32_t magic;

	memcpy(&magic, p, sizeof(magic));
	switch (magic) {
	case VERSION_MAGIC:
		return sizeof(struct version);
	case FRAME_MAGIC:
		return sizeof(struct frame);
	case SWEEP_MAGIC:
		return sizeof(struct sweep_frame);
	case ZOOM_MAGIC:
		return sizeof(struct zoom_frame);
	case PIECE_MAGIC:
		return adsb_piece_size;
	case PACKET_MAGIC:
		return netscan_packet_size;
	case RAW_MAGIC:
		return sizeof(magic) + 4 * RAW_SAMPLES;
	default:
		return 0;
	}
}

/* Search a raw capture for 802.11 frames. Dropped if the mode has changed. */
static void take_raw(const uint8_t *p)
{
	static uint32_t raw[WIFI_PIECE];
	struct packet_entry found[WIFI_FRAMES];
	int i, n;

	if (board.job != JOB_FRAMES || !wifi_mhz)
		return;
	frames_next();
	memcpy(raw, p + 4, sizeof(raw));
	n = wifi_decode(raw, wifi_mhz, found);
	board.pieces++;
	pthread_mutex_lock(&web_lock);
	for (i = 0; i < n; i++)
		packet_log_add(&found[i]);
	pthread_mutex_unlock(&web_lock);
}

/* Process a packet from the decoders of the chip. */
static void take_packet(const uint8_t *p)
{
	struct packet_entry e;

	if (board.job == JOB_FRAMES) {
		if (!wifi_mhz && wifi_packet(p, &board.pieces, &e))
			packet_log_add(&e);
	} else if (board.job > JOB_AIR) {
		netscan_receive(p, seconds_now());
		if (remote_id_packet(p, &e))
			packet_log_add(&e);
	}
}

static void take_version(const uint8_t *p)
{
	struct version v;

	memcpy(&v, p, sizeof(v));
	board.protocol = v.protocol;
	board.features = v.features;
	snprintf(board.build, sizeof(board.build), "%.*s",
		 (int)sizeof(v.build) - 1, v.build);
}

/* Dispatch a frame that does not contain samples. */
static void take_other(const uint8_t *p)
{
	struct sweep_frame h;

	if (p[0] == 'R') {
		take_raw(p);
		return;
	}
	pthread_mutex_lock(&web_lock);
	switch (p[0]) {
	case 'A':
		if (board.job == JOB_AIR)
			adsb_receive(p, seconds_now());
		break;
	case 'V':
		take_version(p);
		break;
	case 'P':
		take_packet(p);
		break;
	case 'Z':
		take_piece(p);
		break;
	default:
		memcpy(&h, p, sizeof(h));
		if (board.job > JOB_AIR)
			netscan_levels(h.mhz, h.level);
		else
			take_hop(&h);
		break;
	}
	pthread_mutex_unlock(&web_lock);
}

/* Subtract the mean: a notch of approx. 30 Hz at the DC spike. */
static void remove_dc(struct frame *f)
{
	static double mean[2];
	double speed, v;
	int i, k;

	if (!dc_samples)
		memset(mean, 0, sizeof(mean));
	for (i = 0; i < FRAME; i++) {
		/* Fast convergence at the start. */
		speed = fmax(.001, 1. / ++dc_samples);
		for (k = 0; k < 2; k++) {
			v = f->iq[i][k];
			mean[k] += (v - mean[k]) * speed;
			f->iq[i][k] = lrint(clamp(v - mean[k], -32768, 32767));
		}
	}
	/* Prevent an overflow, which would occur after 6 h at 100 kS/s. */
	if (dc_samples > 1 << 30)
		dc_samples = 1 << 20;
}

/* Restart the estimation of the DC offset. */
void board_restart_dc(void)
{
	dc_samples = 0;
}

/* Correct the spectral inversion and the DC offset. */
static void correct_frame(struct frame *f)
{
	int i;

	if (board.silent) {
		memset(f->iq, 0, sizeof(f->iq));
	} else if (mirrored) {
		for (i = 0; i < FRAME; i++)
			f->iq[i][1] = -f->iq[i][1];
	}
	if (board.dc_off)
		remove_dc(f);
}

/**
 * is_cut() - check for an incomplete frame
 * @p: start of a frame of the sample stream
 * @n: bytes available, including the following frames
 * @size: size of the frame
 *
 * A command ends the stream. Firmware without protocol.h or with its first
 * version stops in the middle of a frame then, and the reply follows. Its start
 * would be taken for samples. Only checked after a command, because samples can
 * contain any value.
 *
 * Return: number of bytes until the next frame, 0: nothing found.
 */
static size_t is_cut(const uint8_t *p, size_t n, size_t size)
{
	size_t i;

	if (seconds_now() - commanded > CUT_WAIT)
		return 0;
	for (i = 4; i < size && i + 4 <= n; i++) {
		if (frame_size(p + i))
			return i;
	}
	return 0;
}

/**
 * board_read() - wait for the next frame
 * @ms: timeout, ms
 *
 * Frames that do not contain samples are dispatched immediately, and
 * @board.other is set.
 *
 * Return: the samples, valid until the next call, or NULL if there are none.
 */
struct frame *board_read(int ms)
{
	static double since, waited;
	static struct frame f;
	double begin, now;
	size_t skip, size, cut;
	bool samples;
	int n;

	board.other = false;
	for (;;) {
		size = 0;
		for (skip = 0; skip + 4 <= in_len; skip++) {
			size = frame_size(in + skip);
			if (size)
				break;
		}
		/* Only these two are sent without waiting for completion. */
		if (size && (in[skip] == 'A' || in[skip + 1] == 'D')) {
			cut = is_cut(in + skip, in_len - skip, size);
			if (cut) {
				skip += cut;
				in_len -= skip;
				memmove(in, in + skip, in_len);
				continue;
			}
		}
		if (size && in_len - skip >= size) {
			samples = in[skip] == 'S' && in[skip + 1] == 'D';
			if (samples)
				memcpy(&f, in + skip, sizeof(f));
			else
				take_other(in + skip);
			skip += size;
			in_len -= skip;
			memmove(in, in + skip, in_len);
			if (samples) {
				correct_frame(&f);
				return &f;
			}
			board.other = true;
			return NULL;
		}
		in_len -= skip;
		memmove(in, in + skip, in_len);

		begin = seconds_now();
		n = serial_read(board.fd, in + in_len, sizeof(in) - in_len, ms);
		now = seconds_now();
		waited += now - begin;
		if (now - since > 1) {
			board.busy = 1 - fmin(1, waited / (now - since));
			since = now;
			waited = 0;
		}
		if (n <= 0)
			return NULL;
		in_len += n;
		heard += n;
	}
}

/*
 * USB port
 */

static bool stopped(void)
{
	return quit || board_cancel;
}

static void ask_version_once(void)
{
	const double end = seconds_now() + VERSION_WAIT;
	const uint32_t magic = VERSION_MAGIC;
	size_t i;
	int n;

	in_len = 0;
	board_send("\nV\n", 3);
	while (!board.protocol && seconds_now() < end && !stopped()) {
		n = serial_read(board.fd, in + in_len, sizeof(in) - in_len, 50);
		if (n < 0)
			break;
		in_len += n;
		heard += n;
		for (i = 0; i + sizeof(struct version) <= in_len; i++) {
			if (!memcmp(in + i, &magic, sizeof(magic)))
				take_version(in + i);
		}
		/* Keep the start of a reply that is not complete yet. */
		memmove(in, in + i, in_len - i);
		in_len -= i;
	}
}

/*
 * Request the version of the firmware. Everything else that arrives is
 * discarded: it belongs to an earlier operation, and an incomplete frame would
 * conceal the reply from board_read(). Firmware that sends samples, but no
 * version, is too old for this command.
 */
static void ask_version(void)
{
	int i;

	board.protocol = 0;
	board.build[0] = 0;
	board.features = 0;
	for (i = 0; i < VERSION_TRIES && !board.protocol && !stopped(); i++)
		ask_version_once();
}

/* Copy a text from the JSON in @line. Empty if it is not there. */
static void health_text(const char *line, const char *name, char *to, int size)
{
	const char *p = strstr(line, name);

	*to = 0;
	if (p)
		snprintf(to, size, "%.*s", (int)strcspn(p + strlen(name), "\""),
			 p + strlen(name));
}

/* Ask why the board was last restarted, and whether its receiver works. */
static void ask_health(void)
{
	const double end = seconds_now() + VERSION_WAIT;
	size_t i;
	int n;

	board.restart[0] = 0;
	board.receiver[0] = 0;
	board.health[0] = 0;
	if (!(board.features & FEATURE_HEALTH))
		return;
	in_len = 0;
	board_send("\nXW_HEALTH?\n", 12);
	while (seconds_now() < end && !stopped() && in_len < 4096) {
		n = serial_read(board.fd, in + in_len, sizeof(in) - in_len - 1,
				50);
		if (n < 0)
			return;
		in_len += n;
		in[in_len] = 0;
		/* Further replies to V can precede it, they contain zeros. */
		for (i = 0; i < in_len; i++) {
			const char *p = (char *)in + i;

			if (strncmp(p, HEALTH, strlen(HEALTH)) ||
			    !strchr(p, '\n'))
				continue;
			health_text(p, "\"reset\":\"", board.restart,
				    sizeof(board.restart));
			health_text(p, "\"receiver\":\"", board.receiver,
				    sizeof(board.receiver));
			snprintf(board.health, sizeof(board.health), "%.*s",
				 (int)strcspn(p, "\n") -
					 (int)strlen(HEALTH) + 1,
				 p + strlen(HEALTH) - 1);
			return;
		}
	}
}

static void tell_version(const char *path)
{
	static const char *const antennas[] = {
		[ANTENNA_ONBOARD] = "onboard",
		[ANTENNA_CONNECTOR] = "U.FL connector",
		[ANTENNA_OFF] = "off",
	};

	fprintf(stderr, "board on %s", path);
	if (*board.build)
		fprintf(stderr, ", firmware %s", board.build);
	if (board_has_antennas())
		fprintf(stderr, ", antenna: %s", antennas[board.antenna]);
	if (*board.restart)
		fprintf(stderr, ", last restart: %s", board.restart);
	fputc('\n', stderr);
	if (board.protocol < PROTOCOL)
		fputs("The firmware is older than this program. Flash it again, see docs/firmware-install.md\n",
		      stderr);
	else if (board.protocol > PROTOCOL)
		fputs("The firmware is newer than this program. Update this program\n",
		      stderr);
}

/* Report a problem, once. The search is repeated every second. */
static void __printf(1, 2) tell_problem(const char *fmt, ...)
{
	char now[sizeof(board.problem)];
	va_list args;
	char *p;

	va_start(args, fmt);
	vsnprintf(now, sizeof(now), fmt, args);
	va_end(args);
	for (p = now; *p; p++) {
		if (*p == '"' || *p == '\\')
			*p = '/';
	}
	if (!strcmp(now, board.problem))
		return;
	strcpy(board.problem, now);
	fprintf(stderr, "%s\n", now);
}

/* Nothing works with this board. The reason depends on what it has sent. */
static void tell_silence(const char *path)
{
	if (*board.receiver && strcmp(board.receiver, "ok"))
		tell_problem("The board on %s answers, but its receiver did not start (%s). Unplug it and plug it in again",
			     path, board.receiver);
	else if (board.protocol)
		tell_problem("The board on %s has firmware %s, but sends no samples. Unplug it and plug it in again",
			     path, board.build);
	else if (heard)
		tell_problem("%s sends something else (%u bytes). Is this firmware on the board? Flash it again",
			     path, (unsigned int)heard);
	else
		tell_problem("The board on %s does not answer. Unplug it and plug it in again. If this stays, flash it again",
			     path);
}

/* Check whether the device on this port sends samples. */
/* @last: no other port follows, so that one problem is reported, not several. */
static bool try_port(const struct serial_port *port, double khz, int gain,
		     bool last)
{
	const char *path = port->path;
	time_t end;

	board.port = *port;
	board.fd = serial_open(path);
	if (board.fd < 0) {
		/* serial_open() has printed the reason. */
		snprintf(board.problem, sizeof(board.problem),
			 "%.60s cannot be opened, see the terminal", path);
		return false;
	}
	heard = 0;
	ask_version();
	ask_health();
	board_select_antenna();
	board_retune();
	board_tune(khz, gain);
	in_len = 0;
	end = time(NULL) + 2;
	while (time(NULL) <= end && !stopped()) {
		if (board_read(500)) {
			tell_version(path);
			board.problem[0] = 0;
			return true;
		}
	}
	if (last && !stopped())
		tell_silence(path);
	board_close();
	return false;
}

/**
 * board_find() - search for the board and start it
 * @only: port to use if it still exists, or NULL
 * @khz: initial frequency, kHz
 * @gain: see board_tune()
 *
 * Return: true if a board was found.
 */
bool board_find(const char *only, double khz, int gain)
{
	static struct serial_port list[PORTS_MAX];
	bool found = false;
	int i, n;

	n = serial_list(board.search, list, PORTS_MAX);
	for (i = 0; only && i < n; i++) {
		if (!strcmp(list[i].path, only)) {
			list[0] = list[i];
			n = 1;
		}
	}
	if (!n) {
		board.port.path[0] = 0;
		tell_problem("No board found at any USB port. Is it plugged in, with a cable that carries data?");
	}
	for (i = 0; i < n && !found && !stopped(); i++)
		found = try_port(&list[i], khz, gain, i == n - 1);
	return found;
}

void board_close(void)
{
	serial_close(board.fd);
	board.fd = -1;
}
