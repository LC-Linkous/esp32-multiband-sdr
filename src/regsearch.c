// SPDX-License-Identifier: GPL-3.0-only
/*
 * Search the undocumented registers of the oscillator for further LO ratios.
 *
 * The lowest known ratio is 1/6 of the PLL, which ends at 363 MHz. A lower one
 * would be required for 144 MHz. See docs/register-search.md.
 *
 * Method: the 40 MHz crystal of the board is received at each multiple of 40
 * MHz. PLL, ADC and these carriers come from the same crystal, so that an LO
 * ratio r puts them at exactly (k * 40 MHz - r * PLL) in the spectrum. Each
 * register setting is measured at one PLL frequency. If there are lines that
 * were not there before, the PLL is changed, and the ratio follows from how
 * they move. No antenna is required, and it is switched off if possible.
 *
 * Only block 0x62 is written, which is the PLL and the LO, and for the bandwidth
 * 0x67, as the firmware does. Supply voltages and the clock of the CPU are in
 * other blocks. The transmitter is off. The registers lose their contents
 * without power.
 */
#include <complex.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "board.h"
#include "demod.h"
#include "regsearch.h"

#ifdef _WIN32
#include <windows.h>
#endif

#define PI 3.14159265358979323846

#define N RAW_SAMPLES /* FFT size, 4.9 kHz per bin */
#define WIDTH 80. /* MHz, sample rate of the captures */
#define CRYSTAL 40. /* MHz */

#define REGS 32
#define REGS_SHOWN 64
#define LO_REG 16
#define DIVIDER 8 /* bit in LO_REG */
#define NEEDED 3 /* bits in LO_REG without which nothing is received */

#define NEW_LINE 16. /* power relative to the noise, 12 dB */
#define GROWN 4. /* relative to the same line before */
#define HIT 8.
#define EXPLAINED 3
#define EXPLAINED_MAX (N / 20) /* more would hide too much */
#define CENTER_BINS 60
#define BATCH 16 /* settings between two checks of the normal state */
#define FLIPS 3

/* PLL for the first measurement, kHz. Its LOs avoid 802.11 and cellular. */
#define PLL_HOME 2219300

/* PLL for the ratio, kHz. Irregular, so that no two ratios agree at many. */
static const int plls[] = { 2164700, 2231900, 2317300, 2398100, 2452700,
			    2533300, 2621900, 2702300, 2789500, 2876100 };

#define PLLS ((int)ARRAY_SIZE(plls))
#define PLLS_FIRST 4 /* then give up if nothing fits */
#define HITS_FIRST 3
#define HITS 7

/**
 * struct test - one setting of the registers
 * @n: number of registers changed
 * @reg: register numbers
 * @flip: bits to invert, relative to the normal value
 * @divider: state of the divider bit before that
 */
struct test {
	int n;
	uint8_t reg[FLIPS];
	uint8_t flip[FLIPS];
	bool divider;
};

/**
 * struct ratio - possible LO ratio, p / q
 * @known: present without any change
 * @shown: already reported
 * @settings: number of settings that had it
 * @first: one of them, that with the fewest bits
 */
struct ratio {
	short p;
	short q;
	bool known;
	int settings;
	struct test first;
	bool both;
};

static struct ratio ratio[3000];
static int ratios;

static float spectrum[N]; /* relative to the noise */
static double noise_db;
static float normal[N]; /* maximum without changes, both divider states */
/* How often a line turned out not to be a ratio. Ignored from EXPLAINED on. */
static uint8_t explained[N];

static uint8_t original[REGS_SHOWN];
static uint8_t writable[REGS];
static bool delicate[REGS]; /* requires tuning again after each change */
static struct test active; /* now in the registers */
static int gain = 55;
static double home_line[2]; /* dB, main line at PLL_HOME */
static bool lost; /* the board does not answer */
static int tests_done, looked_at, restarts, skipped;

/* Settings after which the board had to be unplugged. */
static struct test banned[50];
static int bans;

static char report_buf[200000];
static struct text report = { .buf = report_buf, .size = sizeof(report_buf) };

/* Print a line, and add it to the report. */
static void __printf(1, 2) say(const char *fmt, ...)
{
	char line[400];
	va_list args;

	va_start(args, fmt);
	vsnprintf(line, sizeof(line), fmt, args);
	va_end(args);
	printf("\r%-78s\n", line);
	fflush(stdout);
	text_add(&report, "%s\n", line);
}

/*
 * Commands, see debug() in src/firmware/main/main.c
 */

static uint8_t in_buf[8192];
static int in_at, in_n;

static int next_byte(void)
{
	const double end = seconds_now() + 2;

	while (in_at == in_n) {
		in_at = 0;
		/* Short, because some drivers wait that long also with data. */
		in_n = serial_read(board.fd, in_buf, sizeof(in_buf), 5);
		/* 0 also means that Ctrl+C has interrupted it. */
		if (in_n < 0 || (!in_n && seconds_now() > end)) {
			in_n = 0;
			lost = true;
			return -1;
		}
	}
	return in_buf[in_at++];
}

/* Discard everything until nothing arrives for 0.3 s. */
static void drain(void)
{
	const double end = seconds_now() + 5;

	while (seconds_now() < end &&
	       serial_read(board.fd, in_buf, sizeof(in_buf), 300) > 0)
		;
	in_at = in_n = 0;
}

static void send_text(const struct text *t)
{
	if (!lost && !serial_write(board.fd, t->buf, t->len))
		lost = true;
}

static void __printf(1, 2) command(const char *fmt, ...)
{
	char buf[100];
	struct text t = { .buf = buf, .size = sizeof(buf) };
	va_list args;

	va_start(args, fmt);
	t.len = vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	send_text(&t);
}

/* Read a reply, "=" and a hexadecimal number. Other lines are ignored. */
static int answer(void)
{
	char line[100];
	int n, c;

	while (!lost) {
		n = 0;
		while ((c = next_byte()) >= 0 && c != '\n') {
			if (n < (int)sizeof(line) - 1)
				line[n++] = c;
		}
		line[n] = 0;
		if (c >= 0 && line[0] == '=')
			return strtol(line + 1, NULL, 16);
	}
	return -1;
}

static int read_reg(int block, int reg)
{
	command("i %x 1 %d\n", block, reg);
	return answer();
}

/* Return: the value that the register has afterward. */
static int write_reg(int block, int reg, int value)
{
	command("I %x 1 %d %x\n", block, reg, value);
	return answer();
}

/*
 * Spectrum
 */

static void fft(float complex *x)
{
	static float complex turn[N / 2];
	float complex a, b;
	int half, i, j, k, bit;

	if (!crealf(turn[0])) {
		for (i = 0; i < N / 2; i++)
			turn[i] = cexp(-2 * I * PI * i / N);
	}
	for (i = 1, j = 0; i < N; i++) {
		for (bit = N / 2; j & bit; bit /= 2)
			j ^= bit;
		j ^= bit;
		if (i < j) {
			a = x[i];
			x[i] = x[j];
			x[j] = a;
		}
	}
	for (half = 1; half < N; half *= 2) {
		for (i = 0; i < N; i += 2 * half) {
			for (k = 0; k < half; k++) {
				a = x[i + k];
				b = x[i + k + half] * turn[k * (N / 2 / half)];
				x[i + k] = a + b;
				x[i + k + half] = a - b;
			}
		}
	}
}

static int compare(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;

	return (x > y) - (x < y);
}

/* Receive a capture and calculate @spectrum. Return: share of full scale. */
static double read_capture(void)
{
	static float complex x[N];
	static float sorted[N];
	static float window[N];
	uint32_t word = 0;
	int i, k, c, re, im, full = 0;
	float noise;

	if (!window[1]) {
		for (i = 0; i < N; i++)
			window[i] = .5 - .5 * cos(2 * PI * i / N);
	}
	while (word != RAW_MAGIC) {
		c = next_byte();
		if (c < 0)
			return 0;
		word = word >> 8 | (uint32_t)c << 24;
	}
	for (i = 0; i < N; i++) {
		word = 0;
		for (k = 0; k < 4; k++) {
			c = next_byte();
			if (c < 0)
				return 0;
			word |= (uint32_t)c << (8 * k);
		}
		re = (int32_t)(word << 22) >> 22;
		im = (int32_t)(word << 12) >> 22;
		full += abs(re) > 500 || abs(im) > 500;
		x[i] = (re + I * im) * window[i];
	}
	fft(x);
	for (i = 0; i < N; i++) {
		spectrum[i] = crealf(x[i]) * crealf(x[i]) +
			      cimagf(x[i]) * cimagf(x[i]);
		sorted[i] = spectrum[i];
	}
	qsort(sorted, N, sizeof(*sorted), compare);
	noise = fmaxf(sorted[N / 2] / .693f, 1e-3f);
	noise_db = 10 * log10(noise);
	for (i = 0; i < N; i++)
		spectrum[i] /= noise;
	return (double)full / N;
}

/* Power relative to the noise at a distance from the LO, MHz. */
static double power_at(double mhz)
{
	const int at = lrint(mhz / WIDTH * N);
	double best = 0;
	int i;

	for (i = at - 1; i <= at + 1; i++)
		best = fmax(best, spectrum[i & (N - 1)]);
	return best;
}

/* Strongest line of the crystal with this ratio, dB. Both directions. */
static double line_db(double r, int khz)
{
	const double x = fmod(r * khz / 1e3, CRYSTAL);

	return 10 * log10(fmax(fmax(power_at(x), power_at(x + CRYSTAL)),
			       fmax(power_at(-x), power_at(-x + CRYSTAL))) +
			  1e-3);
}

/*
 * Settings
 */

static int normal_value(int reg, bool divider)
{
	if (reg != LO_REG)
		return original[reg];
	return divider ? original[reg] | DIVIDER : original[reg] & ~DIVIDER;
}

/* Bits by which a register differs from @original in a test. */
static int flips_of(const struct test *t, int reg)
{
	int i, v = reg == LO_REG && t->divider ? DIVIDER : 0;

	for (i = 0; i < t->n; i++) {
		if (t->reg[i] == reg)
			v ^= t->flip[i];
	}
	return v;
}

/*
 * Change the registers from @active to @t. All in one transfer: the board looks
 * for commands only once per tick of its system. @then: a further command
 */
static void apply(const struct test *t, const char *then)
{
	char buf[400];
	struct text out = { .buf = buf, .size = sizeof(buf) };
	int reg, want, answers = 0;

	for (reg = 0; reg < REGS; reg++) {
		want = flips_of(t, reg);
		if (want == flips_of(&active, reg))
			continue;
		text_add(&out, "I %x 1 %d %x\n", 0x62, reg,
			 original[reg] ^ want);
		answers++;
	}
	text_add(&out, "%s", then);
	if (out.len)
		send_text(&out);
	active = *t;
	while (answers--)
		answer();
}

static void measure(const struct test *t)
{
	apply(t, "R80\n");
	read_capture();
}

static const struct test nothing[2] = { { .divider = false },
					{ .divider = true } };

/* Tune as the firmware does, and restore all registers. */
static void prepare(void)
{
	int reg, v;

	command("N %d 0 %d\n", PLL_HOME, gain);
	answer();
	for (reg = 4; reg <= 5; reg++) {
		v = read_reg(0x67, reg);
		if (v >= 0)
			write_reg(0x67, reg, v & 0xc0); /* 54 MHz */
	}
	for (reg = 0; reg < REGS; reg++) {
		if (writable[reg] && read_reg(0x62, reg) != original[reg])
			write_reg(0x62, reg, original[reg]);
	}
	active = nothing[0];
}

/* Is the main line there, without any change? */
static bool is_normal(void)
{
	int tries;

	for (tries = 0; tries < 3; tries++) {
		measure(&nothing[1]);
		if (lost)
			return false;
		if (line_db(5 / 6., PLL_HOME) > home_line[1] - 8)
			return true;
	}
	return false;
}

/* Connect, and bring the board into a known state. */
static bool connect_board(double seconds)
{
	const double end = seconds_now() + seconds;

	while (!quit && seconds_now() < end) {
		if (board.fd >= 0)
			board_close();
		if (!board_find(NULL, 2440000, -1)) {
			usleep(500000);
			continue;
		}
		board_stop();
		lost = false;
		drain();
		if (board_has_antennas())
			command("B %d\n", ANTENNA_OFF);
		return true;
	}
	return false;
}

/* Ask the user to unplug the board, and connect again. */
static bool replug(void)
{
	const double end = seconds_now() + 600;

	restarts++;
	say("The board does not work normally after the last settings. This ends when it has no power.");
	puts("\aUnplug the board, wait 2 seconds, plug it in again. The search then goes on.\n"
	     "It waits for 10 minutes.");
	while (!quit && seconds_now() < end) {
		if (board.fd >= 0)
			board_close();
		usleep(3000000);
		if (!connect_board(end - seconds_now()))
			break;
		prepare();
		if (!home_line[1] || is_normal())
			return !lost;
	}
	return false;
}

enum { GONE, AGAIN, REPLUGGED };

/*
 * After a setting from which the board does not recover by itself. Return:
 * GONE: the search has to end, AGAIN: tuning was enough, or REPLUGGED.
 */
static int recover(void)
{
	if (!lost) {
		prepare();
		if (is_normal())
			return AGAIN;
	}
	return !quit && replug() ? REPLUGGED : GONE;
}

static int flip_in(const struct test *t, int reg)
{
	int i, flip = 0;

	for (i = 0; i < t->n; i++)
		flip |= t->reg[i] == reg ? t->flip[i] : 0;
	return flip;
}

/* Does it contain a setting that the board does not survive? */
static bool is_banned(const struct test *t)
{
	int i, k, flip;
	bool all;

	for (i = 0; i < bans; i++) {
		all = true;
		for (k = 0; k < banned[i].n; k++) {
			flip = banned[i].flip[k];
			all &= (flip_in(t, banned[i].reg[k]) & flip) == flip;
		}
		if (all)
			return true;
	}
	return false;
}

/*
 * Ratios
 */

static int divisor(int a, int b)
{
	return b ? divisor(b, a % b) : a;
}

static void list_ratios(void)
{
	static const int q[] = { 6, 8, 12, 18, 24, 30, 36, 42, 48, 60, 72, 96 };
	size_t i;
	int p, g, k;

	for (i = 0; i < ARRAY_SIZE(q); i++) {
		for (p = 1; p <= q[i] * 5 / 2; p++) {
			g = divisor(p, q[i]);
			for (k = 0; k < ratios; k++) {
				if (ratio[k].p == p / g &&
				    ratio[k].q == q[i] / g)
					break;
			}
			if (k < ratios)
				continue;
			ratio[ratios].p = p / g;
			ratio[ratios++].q = q[i] / g;
		}
	}
}

/**
 * struct score - how many PLL settings agree with a ratio
 * @side: [direction][line]. The two lines are 40 MHz apart. A signal that is
 *	received has both. The clock itself, leaking into the ADC, has one
 * @any: [direction], at least one of the lines
 * @db: sum of the levels
 */
struct score {
	int8_t side[2][2];
	int8_t any[2];
	float db[2];
};

static struct score score[ARRAY_SIZE(ratio)];

static void add_scores(int khz)
{
	double x, p, best;
	int k, way, side;
	bool any;

	for (k = 0; k < ratios; k++) {
		x = fmod((double)ratio[k].p / ratio[k].q * khz / 1e3, WIDTH);
		for (way = 0; way < 2; way++) {
			any = false;
			best = 1;
			for (side = 0; side < 2; side++) {
				const double at = (way ? x : -x) +
						  side * CRYSTAL;

				if (fabs(remainder(at, WIDTH)) < .3)
					continue;
				p = power_at(at);
				if (p < HIT)
					continue;
				any = true;
				best = fmax(best, p);
				score[k].side[way][side]++;
			}
			score[k].any[way] += any;
			score[k].db[way] += 10 * log10(best);
		}
	}
}

static int best_way(int k)
{
	return score[k].any[1] > score[k].any[0] ||
	       (score[k].any[1] == score[k].any[0] &&
		score[k].db[1] > score[k].db[0]);
}

static int hits(int k)
{
	return score[k].any[best_way(k)];
}

static double level(int k)
{
	const int way = best_way(k);

	return score[k].any[way] ? score[k].db[way] / score[k].any[way] : 0;
}

static bool has_both(int k)
{
	const int way = best_way(k);

	return score[k].side[way][0] >= HITS - 1 &&
	       score[k].side[way][1] >= HITS - 1;
}

/* Measure a setting at other PLL frequencies, and fill in @score. */
static void find_ratios(const struct test *t, bool all)
{
	int value[FLIPS], i, k, n, reg;
	bool fits;

	memset(score, 0, sizeof(score));
	/* The search of the VCO requires the normal state. */
	apply(&nothing[0], "");
	for (n = 0; n < PLLS && !lost && !quit; n++) {
		command("F %d %d\n", plls[n] / 1000, plls[n] % 1000);
		answer();
		/* Tuning can change registers: invert their present bits. */
		for (i = 0; i < t->n; i++) {
			reg = t->reg[i];
			value[i] = read_reg(0x62, reg);
			if (reg == LO_REG)
				value[i] = normal_value(reg, t->divider);
		}
		if (t->divider)
			write_reg(0x62, LO_REG, normal_value(LO_REG, true));
		/* A register can be there twice: write all its bits. */
		for (i = 0; i < t->n; i++)
			write_reg(0x62, t->reg[i],
				  value[i] ^ flip_in(t, t->reg[i]));
		command("R80\n");
		read_capture();
		if (lost)
			break;
		add_scores(plls[n]);
		for (i = 0; i < t->n; i++)
			write_reg(0x62, t->reg[i], value[i]);
		write_reg(0x62, LO_REG, normal_value(LO_REG, false));
		if (all || n != PLLS_FIRST - 1)
			continue;
		fits = false;
		for (k = 0; k < ratios; k++)
			fits |= !ratio[k].known && hits(k) >= HITS_FIRST;
		if (!fits)
			break;
	}
	prepare();
}

static void describe(const struct test *t, char *to, size_t size)
{
	struct text o = { .buf = to, .size = size };
	int reg, flip;

	text_add(&o, "divider %d", t->divider);
	for (reg = 0; reg < REGS; reg++) {
		flip = flip_in(t, reg);
		if (flip)
			text_add(&o, ", register %d: %02x instead of %02x", reg,
				 normal_value(reg, t->divider) ^ flip,
				 normal_value(reg, t->divider));
	}
}

static int bits_in(const struct test *t)
{
	int i, n = 0;

	for (i = 0; i < t->n; i++)
		n += __builtin_popcount(t->flip[i]);
	return n;
}

static void tell_ratio(const struct ratio *r, double db, const struct test *t)
{
	const double low = 2150. * r->p / r->q, high = 2930. * r->p / r->q;
	char what[200];

	describe(t, what, sizeof(what));
	say("NEW RATIO %d/%d, LO %.0f-%.0f MHz, %.0f dB above the noise, %s", r->p,
	    r->q, low, high, db,
	    r->both ? "the crystal is received" :
		      "one line only, perhaps just the clock itself");
	say("    with %s", what);
}

/* Do not measure it again. */
static void ban(const struct test *t)
{
	char what[200];

	describe(t, what, sizeof(what));
	say("The board had to be unplugged after this setting, it is left out from now on: %s",
	    what);
	if (bans < (int)ARRAY_SIZE(banned))
		banned[bans++] = *t;
}

/* Are the lines new, and do they move as with an unknown ratio? */
static void look_closer(const struct test *t)
{
	static bool fresh[N];
	struct ratio *r;
	int i, k, same = 0, found = 0, ignored = 0;

	for (i = 0; i < N; i++)
		fresh[i] = spectrum[i] > NEW_LINE && explained[i] < EXPLAINED &&
			   (normal[i] < 10 || spectrum[i] > GROWN * normal[i]);
	measure(t);
	for (i = 1; i < N - 1; i++)
		same += fresh[i] && power_at(i * WIDTH / N) > NEW_LINE;
	if (!same || lost)
		return; /* a short signal, or an oscillator without lock */
	looked_at++;
	find_ratios(t, false);
	if (lost || quit)
		return;
	for (k = 0; k < ratios; k++) {
		r = &ratio[k];
		if (r->known || hits(k) < HITS)
			continue;
		found++;
		if (!r->settings++ || (has_both(k) && !r->both)) {
			r->first = *t;
			r->both = has_both(k);
			tell_ratio(r, level(k), t);
		} else if (bits_in(t) < bits_in(&r->first)) {
			r->first = *t;
		}
	}
	if (found)
		return;
	/* Do not look at the same lines again and again. */
	for (i = 0; i < N; i++) {
		if (fresh[i] && explained[i] < EXPLAINED)
			explained[i]++;
		ignored += explained[i] == EXPLAINED;
	}
	if (ignored > EXPLAINED_MAX)
		memset(explained, 0, sizeof(explained));
}

static bool has_new_lines(void)
{
	int i;

	for (i = CENTER_BINS; i < N - CENTER_BINS; i++) {
		if (spectrum[i] > NEW_LINE && explained[i] < EXPLAINED &&
		    (normal[i] < 10 || spectrum[i] > GROWN * normal[i]))
			return true;
	}
	return false;
}

/*
 * The search
 */

static struct test batch[BATCH];
static int batched;

static struct {
	const char *name;
	double begin;
	int done;
	int total;
	double told;
} stage;

static void tell_progress(bool force)
{
	const double now = seconds_now(), took = now - stage.begin;

	if (!force && now < stage.told + 1)
		return;
	stage.told = now;
	printf("\r  %s: %d of %d, %.0f min left      ", stage.name, stage.done,
	       stage.total,
	       stage.done ? took / stage.done * (stage.total - stage.done) / 60 :
			    0);
	fflush(stdout);
}

static void run_one(const struct test *t)
{
	if (is_banned(t)) {
		skipped++;
		return;
	}
	measure(t);
	if (!lost && has_new_lines())
		look_closer(t);
}

/* Return: false if the search has to end. */
static bool run_batch(void)
{
	const int n = batched;
	bool careful = false;
	int i, k, how;

	batched = 0;
	for (i = 0; i < n; i++) {
		for (k = 0; k < batch[i].n; k++)
			careful |= delicate[batch[i].reg[k]];
	}
	for (i = 0; i < n && !quit && !lost; i++) {
		run_one(&batch[i]);
		if (careful)
			prepare();
	}
	if (!quit && n && !is_normal()) {
		if (!recover())
			return false;
		/* Something does not return to normal: find it, one by one. */
		for (i = 0; i < n && !quit && !careful; i++) {
			run_one(&batch[i]);
			if (is_normal())
				continue;
			how = recover();
			if (how == GONE)
				return false;
			if (how == REPLUGGED)
				ban(&batch[i]);
			for (k = 0; k < batch[i].n && how == AGAIN; k++)
				delicate[batch[i].reg[k]] = true;
		}
	}
	tests_done += n;
	stage.done += n;
	tell_progress(false);
	return !quit;
}

static bool add_test(const struct test *t)
{
	batch[batched++] = *t;
	return batched < BATCH || run_batch();
}

static void begin_stage(const char *name, int total)
{
	memset(&stage, 0, sizeof(stage));
	memset(explained, 0, sizeof(explained));
	stage.name = name;
	stage.total = total;
	stage.begin = seconds_now();
	tell_progress(true);
}

static bool end_stage(bool good)
{
	good = good && run_batch();
	say("%s: %d of %d settings, %.0f min", stage.name, stage.done,
	    stage.total, (seconds_now() - stage.begin) / 60);
	return good;
}

/* Which bits keep what is written? The others are status, or do not exist. */
static bool find_writable(void)
{
	int reg, bit, v, now;

	for (reg = 0; reg < REGS; reg++) {
		for (bit = 0; bit < 8; bit++) {
			now = read_reg(0x62, reg);
			v = write_reg(0x62, reg, now ^ 1 << bit);
			write_reg(0x62, reg, now);
			if (lost) {
				say("The board stopped at register %d bit %d, which is left out.",
				    reg, bit);
				if (!replug())
					return false;
			} else if (v == (now ^ 1 << bit)) {
				writable[reg] |= 1 << bit;
			}
		}
		original[reg] = read_reg(0x62, reg);
	}
	if (lost)
		return false;
	original[LO_REG] &= ~DIVIDER;
	return true;
}

/* Single bits, with the effect of each one for the documentation. */
static bool search_bits(void)
{
	struct test t = { .n = 1 };
	double line[2], noise[2], usual[2];
	char effect[2][60];
	int reg, bit, d, k, total = 0;

	for (reg = 0; reg < REGS; reg++)
		total += 2 * __builtin_popcount(writable[reg]);
	begin_stage("Single bits", total);
	for (d = 0; d < 2; d++) {
		measure(&nothing[d]);
		usual[d] = noise_db;
	}
	text_add(&report,
		 "\nEffect of each bit, with divider 0 | 1: crystal line, noise\n");
	for (reg = 0; reg < REGS; reg++) {
		for (bit = 0; bit < 8; bit++) {
			if (!(writable[reg] >> bit & 1))
				continue;
			for (d = 0; d < 2; d++) {
				t.reg[0] = reg;
				t.flip[0] = 1 << bit;
				t.divider = d;
				measure(&t);
				line[d] = line_db(d ? 5 / 6. : 1, PLL_HOME) -
					  home_line[d];
				noise[d] = noise_db - usual[d];
				snprintf(effect[d], sizeof(effect[d]),
					 "%+.0f dB, %+.0f dB%s",
					 line[d], noise[d],
					 has_new_lines() ? ", new lines" : "");
				if (!is_normal()) {
					k = recover();
					if (k == GONE)
						return end_stage(false);
					if (k == REPLUGGED)
						ban(&t);
				}
				if (!add_test(&t))
					return end_stage(false);
			}
			if ((fabs(line[0]) > 6 || fabs(line[1]) > 6 ||
				      fabs(noise[0]) > 3 || fabs(noise[1]) > 3 ||
				      strchr(effect[0], 'w') ||
				      strchr(effect[1], 'w')))
				text_add(&report, "  register %2d bit %d: %s | %s\n",
					 reg, bit, effect[0], effect[1]);
			if (!run_batch())
				return end_stage(false);
		}
	}
	text_add(&report, "All others: no clear effect.\n\n");
	return end_stage(true);
}

/* A writable bit */
struct bit {
	uint8_t reg;
	uint8_t mask;
};

static int list_bits(struct bit *list, int from, int to)
{
	int reg, bit, n = 0;

	for (reg = from; reg <= to; reg++) {
		for (bit = 0; bit < 8; bit++) {
			if (!(writable[reg] >> bit & 1) ||
			    (reg == LO_REG && 1 << bit & NEEDED))
				continue;
			list[n++] = (struct bit){ reg, 1 << bit };
		}
	}
	return n;
}

static void add_flip(struct test *t, struct bit b)
{
	t->reg[t->n] = b.reg;
	t->flip[t->n++] = b.mask;
}

/* Two and three bits at once in the registers around the divider bit. */
static bool search_near(void)
{
	struct bit list[3 * 8];
	const int n = list_bits(list, LO_REG, LO_REG + 2);
	struct test t;
	int a, b, c;

	begin_stage("Two and three bits in registers 16 to 18",
		    n * (n - 1) / 2 + n * (n - 1) * (n - 2) / 6);
	for (a = 0; a < n; a++) {
		for (b = a + 1; b < n; b++) {
			for (c = b; c < n; c++) {
				t = (struct test){ 0 };
				add_flip(&t, list[a]);
				add_flip(&t, list[b]);
				if (c > b)
					add_flip(&t, list[c]);
				if (!add_test(&t))
					return end_stage(false);
			}
		}
	}
	return end_stage(true);
}

/* All values of each register. */
static bool search_values(void)
{
	struct test t = { .n = 1 };
	int reg, v, total = 0;

	for (reg = 0; reg < REGS; reg++) {
		v = __builtin_popcount(writable[reg]);
		total += 2 * ((1 << v) - 1 - v);
	}
	begin_stage("All values of each register", total);
	for (reg = 0; reg < REGS; reg++) {
		for (v = 1; v < 256; v++) {
			if (v & ~writable[reg] || !(v & (v - 1)))
				continue;
			t.reg[0] = reg;
			t.flip[0] = v;
			for (t.divider = false;; t.divider = true) {
				if (!add_test(&t))
					return end_stage(false);
				if (t.divider)
					break;
			}
		}
	}
	return end_stage(true);
}

/* One bit each in two different registers. */
static bool search_pairs(void)
{
	static struct bit list[REGS * 8];
	const int n = list_bits(list, 0, REGS - 1);
	struct test t;
	int a, b, total = 0;

	for (a = 0; a < n; a++) {
		for (b = a + 1; b < n; b++)
			total += list[a].reg != list[b].reg;
	}
	begin_stage("Two bits in different registers", total);
	for (a = 0; a < n; a++) {
		for (b = a + 1; b < n; b++) {
			if (list[a].reg == list[b].reg)
				continue;
			t = (struct test){ .divider = true };
			add_flip(&t, list[a]);
			add_flip(&t, list[b]);
			if (!add_test(&t))
				return end_stage(false);
		}
	}
	return end_stage(true);
}

/*
 * Preparation: what is there without any change?
 */

static void list_known(int divider)
{
	char buf[1000] = "";
	struct text t = { .buf = buf, .size = sizeof(buf) };
	int k;

	find_ratios(&nothing[divider], true);
	for (k = 0; k < ratios; k++) {
		if (hits(k) < HITS - 1)
			continue;
		ratio[k].known = true;
		text_add(&t, " %d/%d (%.0f dB)", ratio[k].p, ratio[k].q,
			 level(k));
	}
	say("Known ratios with divider %d:%s", divider, buf);
}

static bool is_known(int p, int q)
{
	int k;

	for (k = 0; k < ratios; k++) {
		if (ratio[k].p == p && ratio[k].q == q)
			return ratio[k].known;
	}
	return false;
}

static void learn_normal(void)
{
	static float top[N];
	int d, i, k;

	memset(top, 0, sizeof(top));
	for (d = 0; d < 2; d++) {
		home_line[d] = 0;
		for (k = 0; k < 12 && !lost; k++) {
			measure(&nothing[d]);
			home_line[d] += line_db(d ? 5 / 6. : 1, PLL_HOME) / 12;
			for (i = 0; i < N; i++)
				top[i] = fmaxf(top[i], spectrum[i]);
		}
	}
	for (i = 0; i < N; i++) {
		normal[i] = 0;
		for (k = -2; k <= 2; k++)
			normal[i] = fmaxf(normal[i], top[(i + k) & (N - 1)]);
	}
}

static void choose_gain(void)
{
	double full = 1;

	while (!lost && gain > 15) {
		prepare();
		command("R80\n");
		full = read_capture();
		if (full < .001)
			break;
		gain -= 5;
	}
}

/* Return: false if the search is not possible with this board. */
static bool learn(void)
{
	int reg;

	list_ratios();
	command("N %d 0 %d\n", PLL_HOME, gain);
	answer();
	for (reg = 0; reg < REGS_SHOWN; reg++)
		original[reg] = read_reg(0x62, reg);
	if (lost)
		return false;
	text_add(&report, "\nRegisters of block 0x62, and the writable bits:\n");
	if (!find_writable())
		return false;
	for (reg = 0; reg < REGS_SHOWN; reg++)
		text_add(&report, "%s%2d: %02x %02x", reg % 8 ? "   " : "\n  ",
			 reg, original[reg], reg < REGS ? writable[reg] : 0);
	text_add(&report, "\n\n");
	choose_gain();
	if (lost)
		return false;
	learn_normal();
	say("Gain %d. Crystal: %.0f dB above the noise with divider 0, %.0f dB with 1",
	    gain, home_line[0], home_line[1]);
	list_known(0);
	list_known(1);
	if (lost || quit)
		return false;
	if (!is_known(1, 1) || !is_known(5, 6)) {
		say("FAIL  The crystal is not visible with the two main ratios. The search would find nothing.");
		return false;
	}
	if (is_known(1, 6))
		say("ok    The crystal is also visible at 1/6, which is much weaker: the search can find weak ratios.");
	else
		say("note  The crystal is not visible at 1/6, which is known to exist. Other weak ratios could be missed.");
	return true;
}

/*
 * The report
 */

static void tell_result(bool complete)
{
	char what[200];
	int k, found = 0;

	text_add(&report, "\n");
	say("%d settings measured, %d of them closer. %s", tests_done - skipped,
	    looked_at,
	    complete ? "The search is complete." : "The search is NOT complete.");
	if (restarts)
		say("The board had to be unplugged %d times, %d settings were left out.",
		    restarts, skipped);
	for (k = 0; k < ratios; k++) {
		const struct ratio *r = &ratio[k];

		if (!r->settings)
			continue;
		found++;
		describe(&r->first, what, sizeof(what));
		say("Ratio %d/%d, LO %.0f-%.0f MHz, in %d settings, %s: %s", r->p,
		    r->q, 2150. * r->p / r->q, 2930. * r->p / r->q, r->settings,
		    r->both ? "received" : "perhaps only the clock", what);
	}
	if (!found)
		say("No new ratio was found.");
}

static bool save(const char *when)
{
	char name[80];
	bool ok;
	FILE *f;

	snprintf(name, sizeof(name), "esp32-registers-%s.txt", when);
	f = fopen(name, "w");
	if (!f) {
		perror(name);
		return false;
	}
	fputs(report.buf, f);
	ok = !ferror(f);
	ok = !fclose(f) && ok;
	if (!ok) {
		perror(name);
		return false;
	}
	printf("\nReport: %s\nIt is in the folder in which this was started. It has no names, no addresses, and\n"
	       "nothing that was received.\n"
	       "Unplug the board once before you use it again: this resets all registers.\n",
	       name);
	return true;
}

/**
 * regsearch() - search for LO ratios and write a report
 * @version: version of this program
 *
 * Return: exit code of the program, 0 also if nothing was found.
 */
int regsearch(const char *version)
{
	const time_t now = time(NULL);
	char when[40];
	bool complete = false, able;

	strftime(when, sizeof(when), "%Y%m%d-%H%M%S", localtime(&now));
	puts("Searches the undocumented registers of the oscillator for a way to lower\n"
	     "frequencies. This can take 2 hours or more. Close the receiver program first.\n"
	     "Ctrl+C ends the search, the report is then written as well.\n"
	     "No antenna is required. Nothing is transmitted on purpose, and only registers of\n"
	     "the oscillator are changed. They are not documented: use a board that you could\n"
	     "replace.\n");
	if (!connect_board(8)) {
		if (!quit)
			printf("No board: %s\n", board.problem);
		return 1;
	}
	say("esp32-multiband-sdr register search, %s", when);
	say("program %s, firmware %s, %s", version,
	    *board.build ? board.build : "unknown",
	    board_has_antennas() ? "XIAO ESP32-C6, antenna off" :
				   "board without an antenna switch");
#ifdef _WIN32
	/* The computer must not go to sleep meanwhile. */
	SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
#endif
	able = learn();
	if (able)
		complete = search_bits() && search_near() && search_values() &&
			   search_pairs();
	if (lost)
		say("FAIL  The board does not answer any more.");
	if (able)
		tell_result(complete);
	if (!lost) {
		prepare();
		if (board_has_antennas())
			command("B %d\n", board.antenna);
	}
	if (!save(when))
		return 1;
	return able ? 0 : 1;
}
