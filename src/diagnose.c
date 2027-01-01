// SPDX-License-Identifier: GPL-3.0-only
/*
 * Checks of a real board, with a report to send to the project.
 *
 * The idea, the choice of the checks and the antenna check are from
 * https://github.com/LC-Linkous/yet-another-esp32-sdr, tools/hw_collect.py and
 * web/js/ui/hwcheck.js, by LC Linkous. Written again in C for the commands of
 * this firmware, so that no Python is required, January 2027.
 *
 * The report contains levels and counts only: no names, no addresses, nothing
 * that was received.
 */
#include <complex.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <sys/utsname.h>
#endif

#include "board.h"
#include "demod.h"
#include "diagnose.h"
#include "netscan.h"

#define PI 3.14159265358979323846

#define FORMAT 1 /* of the report, increment it with every change */
#define PATIENCE 4. /* s without data, then a check is given up */
#define SKIP_FRAMES 120 /* after tuning, 144 ms */

/* The antenna check, values as in hwcheck.js. */
#define ROUNDS 5 /* readings per state */
#define PASSES 6 /* sweeps per reading */
#define CELLS 160 /* maximum width of a band, MHz */
#define FOLLOWS_DB 3. /* a rise that means that the antenna receives */
#define SLIGHT_DB 1.
#define SIGNAL_DB 6. /* above the floor of the band */
#define SIGNAL_WIDTH 20 /* MHz, a wider run counts as several signals */
#define CRYSTAL_STEP 40 /* MHz, frequency of the crystal */
#define MAX_CHANCE .05 /* how often luck alone may pass a band */

enum { GOOD, BAD, NOTE };

static char summary_buf[12000];
static struct text summary = { .buf = summary_buf,
			       .size = sizeof(summary_buf) };
static char json_buf[40000];
static struct text json = { .buf = json_buf, .size = sizeof(json_buf) };
static int failures;

/* Print a line, and add it to the report. */
static void __printf(1, 2) say(const char *fmt, ...)
{
	char line[400];
	va_list args;

	va_start(args, fmt);
	vsnprintf(line, sizeof(line), fmt, args);
	va_end(args);
	puts(line);
	fflush(stdout);
	text_add(&summary, "%s\n", line);
}

static const char *mark(int how)
{
	static const char *const marks[] = { "ok  ", "FAIL", "note" };

	failures += how == BAD;
	return marks[how];
}

/* Wait for samples. Return: NULL if the board does not send any. */
static struct frame *next_frame(void)
{
	const double end = seconds_now() + PATIENCE;
	struct frame *f;

	while (!quit && seconds_now() < end) {
		f = board_read(200);
		if (f)
			return f;
	}
	return NULL;
}

/* Tune, and wait until the samples are from the new frequency. */
static bool tune_to(double khz, int gain)
{
	int i;

	board_retune();
	board_tune(khz, gain);
	for (i = 0; i < SKIP_FRAMES; i++) {
		if (!next_frame())
			return false;
	}
	return true;
}

/*
 * The connection
 */

static void check_stream(void)
{
	const double seconds = 5;
	double begin, took, rate;
	uint32_t first, last, lost = 0;
	struct frame *f;
	int frames = 0, load = 0, gaps, gaps_before;

	if (!tune_to(2440000, -1)) {
		say("%s  samples: the board stopped sending", mark(BAD));
		text_add(&json, ",\n\"stream\":null");
		return;
	}
	f = next_frame();
	if (!f)
		return;
	first = last = f->count;
	gaps_before = f->gaps;
	gaps = f->gaps;
	begin = seconds_now();
	while (seconds_now() < begin + seconds) {
		f = next_frame();
		if (!f)
			break;
		if (f->count - last != FRAME)
			lost += f->count - last - FRAME;
		last = f->count;
		gaps = f->gaps;
		if (f->load > load)
			load = f->load;
		frames++;
	}
	took = seconds_now() - begin;
	rate = (last - first) / took;
	gaps = (gaps - gaps_before) & 255;
	say("%s  samples: %.1f per ms, 100 expected, %u lost, %d gaps, CPU up to %d%%",
	    mark(f && fabs(rate / FS - 1) < .03 && !lost && !gaps ? GOOD : BAD),
	    rate / 1e3, lost, gaps, load);
	text_add(&json,
		 ",\n\"stream\":{\"seconds\":%.1f,\"frames\":%d,\"rate\":%.0f,\"lost\":%u,\"gaps\":%d,\"load\":%d}",
		 took, frames, rate, lost, gaps, load);
}

/*
 * The receiver
 */

/* Mean power of the samples, dB. NAN: no samples. */
static double level_at_gain(double khz, int gain)
{
	double p = 0;
	struct frame *f;
	int i, k;

	if (!tune_to(khz, gain))
		return NAN;
	for (i = 0; i < 50; i++) {
		f = next_frame();
		if (!f)
			return NAN;
		for (k = 0; k < FRAME; k++)
			p += (double)f->iq[k][0] * f->iq[k][0] +
			     (double)f->iq[k][1] * f->iq[k][1];
	}
	return 10 * log10(p / (50. * FRAME) + 1e-3);
}

/*
 * The level of the noise should follow the gain. 2250 MHz: usually quiet. Not a
 * failure, as the values of real boards are not known yet.
 */
static void check_gain(void)
{
	static const int gains[] = { 20, 40, 60 };
	double level[3], rise;
	int i;

	for (i = 0; i < 3; i++)
		level[i] = level_at_gain(2250000, gains[i]);
	rise = level[2] - level[0];
	say("%s  gain: %.0f dB more noise at index 60 than at 20",
	    mark(rise > 6 ? GOOD : NOTE), rise);
	text_add(&json, ",\n\"gain\":[");
	for (i = 0; i < 3; i++) {
		text_add(&json, "%s[%d,", i ? "," : "", gains[i]);
		text_add(&json, isfinite(level[i]) ? "%.1f]" : "null]",
			 level[i]);
	}
	text_add(&json, "]");
}

#define TONE_SAMPLES 12000 /* 120 ms, resolution 8 Hz */

/* Power at a distance from the received center, dB. */
static double power_at(const float complex *x, double hz)
{
	const double complex step = cexp(-2 * PI * I * hz / FS);
	double complex turn = 1, sum = 0;
	int i;

	for (i = 0; i < TONE_SAMPLES; i++) {
		sum += x[i] * turn;
		turn *= step;
	}
	return 20 * log10(cabs(sum) / TONE_SAMPLES + 1e-3);
}

static int compare(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

/* Harmonics of the 40 MHz crystal on the board. No antenna is required. */
static void check_crystal(void)
{
	static const int mhz[] = { 2240, 440, 1880, 2480 };
	static float complex x[TONE_SAMPLES];
	double noise[40], best, at, p, hz, snr;
	struct frame *f;
	size_t i;
	int n, k;

	text_add(&json, ",\n\"crystal\":[");
	for (i = 0; i < ARRAY_SIZE(mhz); i++) {
		if (!tune_to(mhz[i] * 1e3, 60))
			break;
		for (n = 0; n < TONE_SAMPLES; n += FRAME) {
			f = next_frame();
			if (!f)
				break;
			for (k = 0; k < FRAME; k++)
				x[n + k] = f->iq[k][0] + I * f->iq[k][1];
		}
		if (n < TONE_SAMPLES)
			break;
		hz = (mhz[i] * 1e3 - board.center) * 1e3;
		for (k = 0; k < 40; k++)
			noise[k] = power_at(x, hz + (k < 20 ? -9000 : 3000) +
						       (k % 20) * 300);
		qsort(noise, 40, sizeof(*noise), compare);
		best = -999;
		at = 0;
		for (k = -100; k <= 100; k++) {
			p = power_at(x, hz + k * 6);
			if (p > best) {
				best = p;
				at = k * 6;
			}
		}
		snr = best - noise[20];
		if (!i)
			say("%s  crystal at 2240 MHz: %.0f dB above the noise%s",
			    mark(snr > 15 ? GOOD : BAD), snr,
			    snr > 15 ? ". The receiver works" : "");
		else
			say("%s  crystal at %d MHz: %.0f dB above the noise",
			    mark(NOTE), mhz[i], snr);
		text_add(&json, "%s[%d,%.1f,%.0f]", i ? "," : "", mhz[i], snr,
			 at);
	}
	if (!i)
		say("%s  crystal at 2240 MHz: the board stopped sending",
		    mark(BAD));
	text_add(&json, "]");
}

/*
 * Sweeps
 */

/* Start a sweep of @from to @to, MHz. */
static void sweep_begin(int from, int to)
{
	sweep.on = true;
	sweep.zoom = 0;
	sweep.from = from;
	sweep.to = to;
	sweep.looks = 6;
	sweep_start(-1, 0);
}

/* Wait for the end of a pass. Return: false if nothing arrives any more. */
static bool sweep_pass(void)
{
	const unsigned int before = sweep.count;
	double last = seconds_now();

	while (!quit && sweep.count == before) {
		board_read(200);
		if (board.other)
			last = seconds_now();
		if (seconds_now() - last > PATIENCE)
			return false;
	}
	return !quit;
}

static void sweep_end(void)
{
	sweep.on = false;
	board_stop();
	board_retune();
}

static int compare_level(const void *a, const void *b)
{
	return *(const uint8_t *)a - *(const uint8_t *)b;
}

/* One pass over all ranges: floor and strongest level of every section. */
static void check_sweep(void)
{
	uint8_t sorted[HOP_LEVELS], floor[64], top[64];
	double took = seconds_now(), best_at;
	const uint8_t *l;
	int r, h, i, first = 0, low, high;
	bool good;

	sweep_begin(ranges[0].min, ranges[RANGES - 1].max);
	good = sweep_pass();
	took = seconds_now() - took;
	sweep_end();
	say("%s  sweep of all ranges: %s%.1f s", mark(good ? GOOD : BAD),
	    good ? "" : "stopped after ", took);
	text_add(&json, ",\n\"sweep\":{\"seconds\":%.1f,\"ranges\":[", took);
	for (r = 0; r < RANGES; first += ranges[r++].hops) {
		low = 255;
		high = -1;
		best_at = 0;
		for (h = 0; h < ranges[r].hops; h++) {
			l = sweep.level + (first + h) * HOP_LEVELS;
			memcpy(sorted, l, sizeof(sorted));
			qsort(sorted, HOP_LEVELS, 1, compare_level);
			floor[h] = sorted[HOP_LEVELS / 5];
			top[h] = sorted[HOP_LEVELS - 1];
			if (floor[h] < low)
				low = floor[h];
			if (top[h] <= high)
				continue;
			high = top[h];
			for (i = 0; l[i] != high; i++)
				;
			best_at = ranges[r].min + h * HOP +
				  i * (double)HOP / HOP_LEVELS;
		}
		say("      %4d-%4d MHz%s: strongest %.0f dB above the floor, at %.0f MHz",
		    ranges[r].min, ranges[r].max,
		    ranges[r].proven ? "" : " (unverified)", (high - low) / 2.,
		    best_at);
		text_add(&json, "%s\n{\"from\":%d,\"floor\":[", r ? "," : "",
			 ranges[r].min);
		for (h = 0; h < ranges[r].hops; h++)
			text_add(&json, "%s%d", h ? "," : "", floor[h]);
		text_add(&json, "],\"top\":[");
		for (h = 0; h < ranges[r].hops; h++)
			text_add(&json, "%s%d", h ? "," : "", top[h]);
		text_add(&json, "]}");
	}
	text_add(&json, "]}");
}

/* Received with a valid checksum: the whole path from the antenna works. */
static void check_nets(void)
{
	const double end = seconds_now() + 15;
	int wifi, ble;

	board.job = JOB_WIFI | JOB_BLE;
	job_start(0, -1);
	while (!quit && seconds_now() < end) {
		board_read(200);
		if (netscan_due(seconds_now()))
			job_next();
	}
	board.job = JOB_NONE;
	board_stop();
	board_retune();
	wifi = netscan_count(false);
	ble = netscan_count(true);
	say("%s  decoded: %d Wi-Fi networks, %d Bluetooth LE devices%s",
	    mark(wifi + ble ? GOOD : NOTE), wifi, ble,
	    wifi + ble ? "" : ". Are there any nearby?");
	text_add(&json, ",\n\"decoded\":{\"wifi\":%d,\"ble\":%d}", wifi, ble);
}

/*
 * The antenna check: levels in two states, several times in turn. A band counts
 * only if a signal follows the state every time, more often than luck would
 * arrange. See compare() and bandVerdict() in hwcheck.js.
 */

struct band {
	const char *name;
	int from; /* MHz */
	int to;
};

static const struct band bands[] = {
	{ "Wi-Fi and Bluetooth, 2.4 GHz", 2400, 2484 },
	{ "cellular, 1.8 GHz", 1805, 1880 },
	{ "cellular, 1.9 GHz", 1930, 1995 },
	{ "cellular, 2.1 GHz", 2110, 2200 },
	{ "Wi-Fi, 5 GHz", 5180, 5320 },
};

#define BANDS ((int)ARRAY_SIZE(bands))

/* Mean power per MHz, linear. 0: not measured. */
typedef double reading[CELLS];

/* Harmonics of the crystal come from the board itself, with any antenna. */
static bool is_harmonic(int mhz)
{
	return (mhz + 1) % CRYSTAL_STEP <= 2;
}

struct verdict {
	const char *kind;
	double rise; /* dB */
	int mhz;
	int signals;
	double chance;
};

/* Return: false if the board does not answer any more. */
static bool take_reading(const struct band *b, reading out)
{
	int count[CELLS] = { 0 };
	int r, pass, first = 0, a, z, h, i, cell;
	const uint8_t *l;

	memset(out, 0, sizeof(reading));
	sweep_begin(b->from, b->to);
	for (pass = 0; pass < PASSES; pass++) {
		if (!sweep_pass())
			return false;
		first = 0;
		for (r = 0; r < RANGES; first += ranges[r++].hops) {
			if (!sweep_part(r, b->from, b->to, &a, &z))
				continue;
			for (h = 0; h < (z - a) / HOP; h++) {
				l = sweep.level +
				    (first + (a - ranges[r].min) / HOP + h) *
					    HOP_LEVELS;
				for (i = 0; i < HOP_LEVELS; i++) {
					cell = a + h * HOP +
					       i * HOP / HOP_LEVELS - b->from;
					if (cell < 0 || cell >= b->to - b->from)
						continue;
					out[cell] += pow(10, l[i] / 20.);
					count[cell]++;
				}
			}
		}
	}
	sweep_end();
	for (i = 0; i < b->to - b->from; i++)
		out[i] /= count[i] ? count[i] : 1;
	return true;
}

static double to_db(double p)
{
	return 10 * log10(p + 1e-9);
}

/* How often the readings sort themselves like this with nothing changed. */
static double luck(int signals, int n)
{
	double ways = 1;
	int i;

	for (i = 1; i <= n; i++)
		ways = ways * (n + i) / i;
	return signals ? fmin(1, signals / ways) : 1;
}

/* Compare the readings with the antenna, @a, to those without, @b. */
static struct verdict judge(const struct band *band, reading *a, reading *b,
			    int n)
{
	struct verdict v = { .rise = NAN };
	const int cells = band->to - band->from;
	double with[CELLS], without[CELLS], low[CELLS], floor, least, most;
	int i, k, run = 0, top = -1, held = -1;

	for (i = 0; i < cells; i++) {
		with[i] = without[i] = 0;
		for (k = 0; k < n; k++) {
			with[i] += a[k][i] / n;
			without[i] += b[k][i] / n;
		}
		with[i] = to_db(with[i]);
		without[i] = to_db(without[i]);
		low[i] = fmin(with[i], without[i]);
	}
	qsort(low, cells, sizeof(*low), compare);
	floor = low[(cells - 1) / 5];

	for (i = 0; i < cells; i++) {
		const double rise = with[i] - without[i];

		if (is_harmonic(band->from + i))
			continue;
		if (fmax(with[i], without[i]) < floor + SIGNAL_DB) {
			run = 0;
			continue;
		}
		if (run++ % SIGNAL_WIDTH == 0)
			v.signals++;
		if (top < 0 || rise > with[top] - without[top])
			top = i;
		least = INFINITY;
		most = 0;
		for (k = 0; k < n; k++) {
			least = fmin(least, a[k][i]);
			most = fmax(most, b[k][i]);
		}
		if (least > most &&
		    (held < 0 || rise > with[held] - without[held]))
			held = i;
	}
	v.chance = luck(v.signals, n);
	if (top < 0) {
		v.kind = "quiet";
		return v;
	}
	if (held >= 0)
		top = held;
	v.rise = with[top] - without[top];
	v.mhz = band->from + top;
	if (held >= 0 && v.rise >= FOLLOWS_DB)
		v.kind = v.chance <= MAX_CHANCE ? "follows" : "likely";
	else if (held >= 0 && v.rise >= SLIGHT_DB && v.chance <= MAX_CHANCE)
		v.kind = "slight";
	else
		v.kind = v.rise >= FOLLOWS_DB ? "unsteady" : "none";
	return v;
}

static reading readings[3][BANDS][ROUNDS];

/* Report one antenna. @with and @without: index in @readings. */
static void judge_antenna(const char *name, int with, int without, int rounds,
			  bool must)
{
	bool follows = false, signals = false;
	struct verdict v[BANDS];
	int i;

	text_add(&json, ",\n\"antenna %s\":[", name);
	for (i = 0; i < BANDS; i++) {
		v[i] = judge(&bands[i], readings[with][i], readings[without][i],
			     rounds);
		follows |= !strcmp(v[i].kind, "follows");
		signals |= v[i].signals > 0;
		text_add(&json, "%s{\"from\":%d,\"verdict\":\"%s\"",
			 i ? "," : "", bands[i].from, v[i].kind);
		if (isfinite(v[i].rise))
			text_add(&json, ",\"rise\":%.1f,\"mhz\":%d",
				 v[i].rise, v[i].mhz);
		text_add(&json, ",\"signals\":%d,\"chance\":%.3f}",
			 v[i].signals, v[i].chance);
	}
	text_add(&json, "]");

	if (follows)
		say("%s  antenna %s: it receives", mark(GOOD), name);
	else if (!signals)
		say("%s  antenna %s: no signal here to test it with",
		    mark(NOTE), name);
	else
		say("%s  antenna %s: no clear difference with and without it%s",
		    mark(must ? BAD : NOTE), name,
		    must ? "" : ". Expected if none is connected");
	for (i = 0; i < BANDS; i++) {
		if (!isfinite(v[i].rise))
			say("      %s: quiet", bands[i].name);
		else
			say("      %s: %+.0f dB at %d MHz, %s", bands[i].name,
			    v[i].rise, v[i].mhz, v[i].kind);
	}
}

static bool read_bands(int state, int round)
{
	int i;

	for (i = 0; i < BANDS; i++) {
		if (!take_reading(&bands[i], readings[state][i][round]))
			return false;
	}
	return true;
}

/* The board switches its antennas by itself. */
static bool switch_antennas(void)
{
	static const int states[] = { ANTENNA_ONBOARD, ANTENNA_CONNECTOR,
				      ANTENNA_OFF };
	const int before = board.antenna;
	int round, i;

	for (round = 0; round < ROUNDS; round++) {
		printf("      antenna check, round %d of %d\n", round + 1,
		       ROUNDS);
		fflush(stdout);
		for (i = 0; i < 3; i++) {
			board.antenna = states[i];
			board_select_antenna();
			if (!read_bands(i, round))
				return false;
		}
	}
	board.antenna = before;
	board_select_antenna();
	return true;
}

/* Return: false at the end of the input, or if the answer starts with n. */
static bool ask(const char *question)
{
	char line[20];

	printf("%s", question);
	fflush(stdout);
	return fgets(line, sizeof(line), stdin) && *line != 'n' &&
	       *line != 'N' && !quit;
}

/* Boards without a switch: the user changes the antenna. */
static bool cover_antenna(int *rounds)
{
	for (*rounds = 0; *rounds < ROUNDS; ++*rounds) {
		printf("Round %d of %d\n", *rounds + 1, ROUNDS);
		if (!ask("  Leave the antenna free, hands away. Press Enter ") ||
		    !read_bands(0, *rounds) ||
		    !ask("  Wrap your hand around the antenna, and keep it there. Press Enter ") ||
		    !read_bands(2, *rounds))
			return false;
	}
	return true;
}

static void check_antennas(void)
{
	int rounds = ROUNDS;

	if (board_has_antennas()) {
		if (!switch_antennas()) {
			say("%s  antenna check: the board stopped sending",
			    mark(BAD));
			return;
		}
		judge_antenna("onboard", 0, 2, rounds, true);
		judge_antenna("U.FL", 1, 2, rounds, false);
		return;
	}
	puts("\nThis board cannot switch its antenna off. To check the antenna, you cover it\n"
	     "with your hand when asked, 5 times. Do not unplug it: the connectors wear out.");
	if (!ask("Press Enter to do this, or type n to leave it out: ") ||
	    !cover_antenna(&rounds)) {
		say("%s  antenna check: left out", mark(NOTE));
		return;
	}
	judge_antenna("by hand", 0, 2, rounds, false);
}

/*
 * The report
 */

static void write_system(void)
{
#ifdef _WIN32
	text_add(&json, ",\n\"system\":\"Windows\"");
#else
	struct utsname u;

	if (!uname(&u))
		text_add(&json, ",\n\"system\":\"%s %s\"", u.sysname,
			 u.machine);
#endif
}

static bool save(const char *when)
{
	char name[80];
	bool ok;
	FILE *f;

	snprintf(name, sizeof(name), "esp32-diagnostics-%s.txt", when);
	f = fopen(name, "w");
	if (!f) {
		perror(name);
		return false;
	}
	fputs(summary.buf, f);
	fprintf(f, "\nFor programs:\n%s\n}\n", json.buf);
	ok = !ferror(f);
	ok = !fclose(f) && ok;
	if (!ok) {
		perror(name);
		return false;
	}
	printf("\nReport: %s\nIt is in the folder in which this was started.\n", name);
	puts("It has levels and counts only: no names, no addresses, nothing that was received.\n"
	     "To send it, drop the file into the form at:\n"
	     "https://github.com/LC-Linkous/esp32-multiband-sdr/issues/new?template=hardware_report.yml");
	return true;
}

static bool find_board(void)
{
	const double end = seconds_now() + 8;

	while (!quit && seconds_now() < end) {
		if (board_find(NULL, 2440000, -1))
			return true;
	}
	return false;
}

/**
 * diagnose() - check the board and write the report
 * @version: version of this program
 *
 * Return: exit code of the program, 1 if a check has failed.
 */
int diagnose(const char *version)
{
	const time_t now = time(NULL);
	char when[40];
	bool found;

	strftime(when, sizeof(when), "%Y%m%d-%H%M%S", localtime(&now));
	puts("This takes 2 to 4 minutes. Close the receiver program first, or press\n"
	     "Disconnect on its page. Ctrl+C stops the test.\n");
	found = find_board();
	say("esp32-multiband-sdr diagnostics, %s", when);
	say("program %s, firmware %s, %s", version,
	    *board.build ? board.build : "unknown",
	    board_has_antennas() ? "XIAO ESP32-C6" : "board without a switch");
	text_add(&json, "{\"kind\":\"esp32-multiband-sdr-diagnostics\",\"format\":%d",
		 FORMAT);
	text_add(&json, ",\n\"when\":\"%s\",\"program\":\"%s\",\"firmware\":\"",
		 when, version);
	text_add_quoted(&json, board.build);
	text_add(&json, "\",\"protocol\":%d,\"features\":%d", board.protocol,
		 board.features);
	write_system();
	text_add(&json, ",\n\"health\":%s", *board.health ? board.health : "null");

	if (!found) {
		say("%s  connection: %s", mark(BAD),
		    *board.problem ? board.problem : "no board found");
		text_add(&json, ",\n\"problem\":\"%s\"", board.problem);
	} else {
		say("%s  connection%s%s", mark(GOOD),
		    *board.restart ? ", last restart: " : "", board.restart);
		check_stream();
		check_gain();
		check_crystal();
		check_sweep();
		check_nets();
		check_antennas();
	}
	if (quit)
		return 1;
	if (failures)
		say("%d check%s failed", failures, failures > 1 ? "s" : "");
	else
		say("All checks passed");
	text_add(&json, ",\n\"failed\":%d", failures);
	if (!save(when))
		return 1;
	return failures > 0;
}
