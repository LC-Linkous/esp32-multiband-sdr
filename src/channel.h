/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Channel filter and FM discriminator, common to all FM and FSK decoders.
 */
#ifndef _CHANNEL_H
#define _CHANNEL_H

#include <complex.h>

#define CHANNEL_TAPS 101

/**
 * struct channel - filter state
 * @x: delay line, stored twice to provide a contiguous window
 * @prev: previous filtered sample, for the discriminator
 * @half: one-sided bandwidth, Hz, 0: mixer and filter disabled
 * @h: filter coefficients, computed at the first sample
 * @phase: mixer phase, cycles
 * @at: write index in @x
 */
struct channel {
	float complex x[2 * CHANNEL_TAPS];
	float complex prev;
	float half;
	float h[CHANNEL_TAPS];
	double phase;
	int at;
};

float channel_sample(struct channel *c, float complex y, double off);

#endif /* _CHANNEL_H */
