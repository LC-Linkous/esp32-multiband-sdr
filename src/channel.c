// SPDX-License-Identifier: GPL-3.0-only
/*
 * Channel filter and FM discriminator.
 */
#include <math.h>

#include "channel.h"
#include "demod.h"

static void filter_init(struct channel *c)
{
	const double cut = c->half / FS;
	double t, sinc;
	int i;

	for (i = 0; i < CHANNEL_TAPS; i++) {
		t = i - CHANNEL_TAPS / 2;
		sinc = t ? sin(2 * M_PI * cut * t) / (M_PI * t) : 2 * cut;
		c->h[i] = sinc * kaiser(t / (CHANNEL_TAPS / 2 + 1));
	}
}

/* Mix the channel to 0 Hz and apply the low-pass filter. @off: kHz. */
static float complex filter(struct channel *c, float complex y, double off)
{
	float re = 0, im = 0;
	int i;

	y *= (float complex)cexp(-2 * I * M_PI * c->phase);
	c->phase += off * 1e3 / FS;
	c->phase -= floor(c->phase);

	c->x[c->at] = y;
	c->x[c->at + CHANNEL_TAPS] = y;
	c->at = (c->at + 1) % CHANNEL_TAPS;
	for (i = 0; i < CHANNEL_TAPS; i++) {
		re += c->h[i] * crealf(c->x[c->at + i]);
		im += c->h[i] * cimagf(c->x[c->at + i]);
	}
	return re + I * im;
}

/**
 * channel_sample() - filter and demodulate one sample
 * @c: channel state
 * @y: I/Q sample
 * @off: offset of the channel from the center of the input, kHz. Not used if
 *	the filter is disabled
 *
 * Return: instantaneous frequency relative to the channel center, Hz.
 */
float channel_sample(struct channel *c, float complex y, double off)
{
	float f;

	if (c->half) {
		if (!c->h[CHANNEL_TAPS / 2])
			filter_init(c);
		y = filter(c, y, off);
	}
	f = cargf(y * conjf(c->prev)) * (float)(FS / (2 * M_PI));
	c->prev = y;
	return f;
}
