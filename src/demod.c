// SPDX-License-Identifier: GPL-3.0-only
/*
 * Demodulator: 100 kS/s I/Q in, 48 kHz audio out.
 *
 * Per sample: frequency shift of the tuned signal to 0 Hz, channel filter,
 * demodulation, resampling to the audio rate.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>

#include "demod.h"
#include "util.h"

#define CW_TONE 700 /* Hz, audio tone of a carrier at the tuned frequency */

struct demod demod = {
	.gain = .001f,
	.squelch = SQUELCH_OFF,
	.rstep = (double)FS / AUDIO,
};

const char *const mode_names[MODES] = {
	[AM] = "AM",   [FM] = "FM",   [NFM] = "NFM",
	[USB] = "USB", [LSB] = "LSB", [CW] = "CW",
};

const struct width_limits width_limits[MODES] = {
	[AM] = { 1000, 30000 }, [FM] = { 5000, 40000 }, [NFM] = { 3000, 20000 },
	[USB] = { 300, 8000 },	[LSB] = { 300, 8000 },	[CW] = { 50, 1000 },
};

/* Default channel filter edges, Hz relative to the tuned frequency. */
static const struct {
	float lo;
	float hi;
} passband[MODES] = {
	[AM] = { -5000, 5000 },	 [FM] = { -8000, 8000 },
	[NFM] = { -5500, 5500 }, [USB] = { 300, 2700 },
	[LSB] = { -2700, -300 }, [CW] = { CW_TONE - 150, CW_TONE + 150 },
};

/* Modified Bessel function of the first kind, order 0. */
static double bessel_i0(double x)
{
	double sum = 1, t = 1;
	int k;

	for (k = 1; k < 30; k++) {
		t *= x / 2 / k;
		sum += t * t;
	}
	return sum;
}

/**
 * kaiser() - Kaiser window, beta = 7
 * @u: normalized position in the window, -1 to 1
 *
 * Return: window value, 1 at the center, 1/168 near the ends, 0 at and beyond
 * them.
 */
double kaiser(double u)
{
	if (u * u >= 1)
		return 0;
	return bessel_i0(7 * sqrt(1 - u * u)) / bessel_i0(7);
}

/**
 * mode_by_name() - look up a mode by name
 * @name: mode name, case insensitive
 *
 * Return: the mode, or MODES if the name is unknown.
 */
int mode_by_name(const char *name)
{
	int mode = 0;

	while (mode < MODES && strcasecmp(name, mode_names[mode]))
		mode++;
	return mode;
}

/**
 * demod_set_width() - compute the channel filter
 * @width: bandwidth, Hz
 *
 * SSB: the edge next to the carrier is fixed. Other modes: the filter is
 * symmetric around the center of the default passband.
 */
void demod_set_width(int width)
{
	float lo = passband[demod.mode].lo;
	float hi = passband[demod.mode].hi;
	double mid, half, t, sinc;
	int i;

	if (demod.mode == USB) {
		hi = lo + width;
	} else if (demod.mode == LSB) {
		lo = hi - width;
	} else {
		const float c = (lo + hi) / 2;

		lo = c - width / 2.f;
		hi = c + width / 2.f;
	}
	demod.width = width;

	/* Windowed sinc low-pass, shifted to the center of the passband. */
	mid = (lo + hi) / 2 / FS;
	half = (hi - lo) / 2 / FS;
	for (i = 0; i < DEMOD_TAPS; i++) {
		t = i - DEMOD_TAPS / 2;
		sinc = t ? sin(2 * M_PI * half * t) / (M_PI * t) : 2 * half;
		/* Conjugate, because channel_filter() does not reverse h. */
		demod.h[i] = sinc * kaiser(t / (DEMOD_TAPS / 2 + 1)) *
			     cexp(-2 * I * M_PI * mid * t);
	}
}

/**
 * demod_set_mode() - set the mode and its default filter width
 * @mode: AM ... CW
 */
void demod_set_mode(int mode)
{
	demod.mode = mode;
	demod_set_width(lrint(passband[mode].hi - passband[mode].lo));
	demod.gain = .001f;
}

/**
 * demod_set_squelch() - enable or disable the squelch
 * @how: 0: off, 1: set the threshold 6 dB above the present level, 2: automatic
 */
void demod_set_squelch(int how)
{
	demod.squelch_auto = how == 2;
	/* Automatic: closed until the noise is known. */
	demod.squelch = how == 2 ? 200 :
			how == 1 ? demod_level() + 6 :
				   SQUELCH_OFF;
}

/* Differences to the noise, dB, at which the automatic squelch changes. */
#define NOISE_OPEN 8
#define NOISE_CLOSE 4

/**
 * demod_follow_noise() - set the threshold of the automatic squelch
 * @noise: noise within a width of 1 Hz, dB. Not finite: unknown
 *
 * To be called after each change of @noise.
 */
void demod_follow_noise(float noise)
{
	bool open;

	if (!demod.squelch_auto || !isfinite(noise))
		return;
	open = demod_level() >= demod.squelch;
	demod.squelch = noise + 10 * log10f(demod.width) +
			(open ? NOISE_CLOSE : NOISE_OPEN);
}

/* Signal power within the channel filter, dB relative to 1 LSB. */
float demod_level(void)
{
	return 10 * log10f(demod.power + .000000001f);
}

/**
 * demod_init() - compute the polyphase filter of the resampler
 *
 * Low-pass with a cutoff of 20 kHz, one set of taps per fractional position
 * between two input samples.
 */
void demod_init(void)
{
	const double cut = .4;
	double t, sinc;
	int step, i;

	for (step = 0; step <= RESAMPLE_STEPS; step++) {
		for (i = 0; i < RESAMPLE_TAPS; i++) {
			t = i - RESAMPLE_TAPS / 2 + 1 -
			    (double)step / RESAMPLE_STEPS;
			sinc = t ? sin(M_PI * cut * t) / (M_PI * t) : cut;
			demod.resample[step][i] =
				sinc * kaiser(t / (RESAMPLE_TAPS / 2));
		}
	}
}

/* Real arithmetic allows the compiler to vectorize the loop. */
static float complex channel_filter(float complex s)
{
	const float *h = (const float *)demod.h;
	float re = 0, im = 0;
	const float *x;
	int i;

	demod.x[demod.at] = s;
	demod.x[demod.at + DEMOD_TAPS] = s;
	if (++demod.at == DEMOD_TAPS)
		demod.at = 0;

	x = (const float *)(demod.x + demod.at);
	for (i = 0; i < 2 * DEMOD_TAPS; i += 2) {
		re += x[i] * h[i] - x[i + 1] * h[i + 1];
		im += x[i] * h[i + 1] + x[i + 1] * h[i];
	}
	return re + I * im;
}

/* FM discriminator: phase difference between consecutive samples. */
static float demod_fm(float complex y)
{
	const float deviation = demod.mode == FM ? 5000 : 2500;
	float a;

	/* Nominal deviation corresponds to half of full scale. */
	a = cargf(y * conjf(demod.prev)) * (float)(FS / (2 * M_PI)) * .5f /
	    deviation;

	/* Deemphasis, time constant 130 us. */
	demod.deemph += (a - demod.deemph) * .075f;
	if (demod.mode == FM)
		return demod.deemph;

	/* NFM: additional low-pass, removes noise above the voice band. */
	demod.voice += (demod.deemph - demod.voice) * .2f;
	return demod.voice;
}

/*
 * AGC. Target amplitude 0.3, gain at most 1. Above 0.5 the gain is reduced
 * immediately, otherwise with a time constant of 0.1 s down and 1 s up.
 */
static float level_control(float a)
{
	const float want = .3f / (fabsf(a) + .000001f);
	float speed;

	if (demod.gain * fabsf(a) > .5f) {
		demod.gain = .5f / fabsf(a);
	} else {
		speed = want > demod.gain ? .00001f : .0001f;
		demod.gain += (fminf(want, 1) - demod.gain) * speed;
	}
	return a * demod.gain;
}

/**
 * resample() - convert audio from 100 kS/s to 48 kS/s
 * @a: input sample at 100 kS/s
 * @out: output sample at 48 kS/s, if one is due
 *
 * Return: true if @out was written.
 */
static bool resample(float a, float *out)
{
	const float *h, *x;
	float sum = 0;
	int i;

	demod.audio[demod.audio_at] = a;
	demod.audio[demod.audio_at + RESAMPLE_TAPS] = a;
	if (++demod.audio_at == RESAMPLE_TAPS)
		demod.audio_at = 0;

	demod.rt -= 1;
	if (demod.rt >= 0)
		return false;

	h = demod.resample[(int)((demod.rt + 1) * RESAMPLE_STEPS + .5)];
	x = demod.audio + demod.audio_at;
	for (i = 0; i < RESAMPLE_TAPS; i++)
		sum += x[i] * h[i];
	*out = sum;
	demod.rt += demod.rstep;
	return true;
}

/**
 * demod_sample() - demodulate one I/Q sample
 * @s: input sample at 100 kS/s
 * @out: audio sample at 48 kS/s, if one is due
 *
 * Return: true if @out was written, on average for 48 of 100 input samples.
 */
bool demod_sample(float complex s, float *out)
{
	float complex y;
	float mag, a;

	s *= cexp(-2 * I * M_PI * demod.phase);
	demod.phase += demod.turn;
	demod.phase -= floor(demod.phase);

	y = channel_filter(s);
	mag = cabsf(y);
	demod.power += (mag * mag - demod.power) * .001f;

	switch (demod.mode) {
	case FM:
	case NFM:
		a = demod_fm(y);
		break;
	case AM:
		demod.dc += (mag - demod.dc) * .0003f;
		a = level_control(mag - demod.dc);
		break;
	default:
		/* SSB and CW: the filter has removed the other sideband. */
		a = level_control(crealf(y));
		break;
	}
	demod.prev = y;

	if (demod_level() < demod.squelch)
		a = 0;
	return resample(a, out);
}

/*
 * Self-test with synthetic signals: each mode must output the expected tone and
 * reject the adjacent channel or the other sideband.
 */

#define TEST_SECONDS 2.5
#define TEST_OFFSET 1234 /* Hz, signal offset from the center frequency */

/* Amplitude of the tone at @hz in @n samples of audio, Hann window. */
static double tone_level(const float *x, int n, double hz)
{
	double complex sum = 0;
	int i;

	for (i = 0; i < n; i++)
		sum += x[i] * (.5 - .5 * cos(2 * M_PI * i / n)) *
		       cexp(-2 * I * M_PI * hz / AUDIO * i);
	return cabs(sum) * 4 / n;
}

/**
 * test_signal() - generate one sample of a synthetic signal
 * @mode: modulation. AM, FM and NFM carry a 1 kHz tone
 * @t: time, s
 * @hz: SSB and CW: offset of the signal from the carrier, Hz
 * @fm: FM and NFM: phase accumulator, rad
 *
 * Return: the sample, carrier amplitude 1.
 */
static double complex test_signal(int mode, double t, double hz, double *fm)
{
	const double tone = cos(2 * M_PI * 1000 * t);

	switch (mode) {
	case AM:
		return 1 + .8 * tone;
	case FM:
	case NFM:
		*fm += 2 * M_PI * (mode == FM ? 3000 : 1500) * tone / FS;
		return cexp(I * *fm);
	default:
		return cexp(2 * I * M_PI * hz * t);
	}
}

/**
 * test_mode() - test one mode
 * @mode: AM ... CW
 * @wrong: generate a signal to be rejected: AM, FM and NFM: adjacent channel,
 *	SSB and CW: opposite side of the carrier
 *
 * Return: true if the test passed.
 */
static bool test_mode(int mode, bool wrong)
{
	static float audio[AUDIO * 3];
	const double hz = mode == CW ? CW_TONE : 1000;
	const double side = (mode == LSB) != wrong ? -hz : hz;
	const char *what = "opposite sideband:";
	double shift = TEST_OFFSET;
	double fm = 0, all = 0;
	double tone, rest, snr, left, t;
	double complex s;
	const float *last;
	int n = 0, i, re, im;
	bool ok;

	if (wrong && mode == NFM) {
		shift += 12500;
		what = "adjacent, 12.5 kHz:";
	} else if (wrong && mode < NFM) {
		shift += 25000;
		what = "adjacent, 25 kHz:";
	}

	demod_set_mode(mode);
	demod.turn = (double)TEST_OFFSET / FS;
	for (i = 0; i < FS * TEST_SECONDS; i++) {
		t = (double)i / FS;
		s = 300 * test_signal(mode, t, side, &fm);
		re = rand() % 2001 - 1000;
		im = rand() % 2001 - 1000;
		s = s * cexp(2 * I * M_PI * shift * t) + (re + I * im) * .003;
		n += demod_sample(s, audio + n);
	}

	/* Evaluate the last second, after filters and AGC have settled. */
	last = audio + n - AUDIO;
	for (i = 0; i < AUDIO; i++)
		all += last[i] * last[i] / AUDIO;
	tone = tone_level(last, AUDIO, hz);
	rest = all - tone * tone / 2;
	snr = 10 * log10(tone * tone / 2 / (rest > 1 / 1e12 ? rest : 1 / 1e12));

	if (wrong) {
		left = 10 * log10(demod.power);
		ok = left < 10;
		printf("%s %-3s rejects %-20s %6.1f dB residual, input 49.5 dB\n",
		       ok ? "ok  " : "FAIL", mode_names[mode], what, left);
	} else {
		ok = snr > 25 && tone > .1 &&
		     abs(n - (int)(AUDIO * TEST_SECONDS)) < 3;
		printf("%s %-3s tone %4.0f Hz, level %.2f, ",
		       ok ? "ok  " : "FAIL", mode_names[mode], hz, tone);
		printf("SNR %5.1f dB, %d samples in 2.5 s\n", snr,
		       n);
	}
	return ok;
}

/* Return: number of failed tests. */
int demod_test(void)
{
	int mode, bad = 0;

	for (mode = 0; mode < MODES; mode++) {
		bad += !test_mode(mode, false);
		bad += !test_mode(mode, true);
	}
	return bad;
}
