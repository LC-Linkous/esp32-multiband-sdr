/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * High-resolution spectrum of a narrow segment. Used by the firmware.
 *
 * The samples of one bank are mixed by a quarter of the sample rate, which
 * moves the center of the segment to 0. They are low-pass filtered and
 * decimated by 16. The FFT of the result has 16 times the resolution of an FFT
 * of the same length on the original samples.
 */
#ifndef _ZOOM_H
#define _ZOOM_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "protocol.h"

#define ZOOM_STEP 16 /* decimation factor */
#define ZOOM_TAPS 160 /* filter length, a multiple of 4 */
#define ZOOM_BINS ZOOM_LEVELS /* of 1024, the others are in the transition band */
#define ZOOM_SKIP 64 /* oldest samples, possibly corrupted */
/* Output samples per bank of 16384. */
#define ZOOM_N ((16384 - ZOOM_SKIP - ZOOM_TAPS) / ZOOM_STEP)

static int16_t zoom_taps[ZOOM_TAPS];
static uint8_t zoom_lift[ZOOM_BINS]; /* level correction, 0.5 dB */
static int16_t *zoom_window;

static float zoom_bessel(float x)
{
	float sum = 1, part = 1;

	for (int k = 1; k < 20; k++) {
		part *= x / 2 / k;
		sum += part * part;
	}
	return sum;
}

/**
 * zoom_init() - calculate the filter, the window and the level correction
 * @window: buffer for ZOOM_N values
 *
 * The filter is a Kaiser low-pass with a two-sided bandwidth equal to the
 * output rate and a stopband attenuation of 55 dB, followed by a moving average
 * of 16 samples. The average has zeros at the frequencies that alias to the
 * center of the segment. One of them is the LO, with the DC offset of the
 * receiver and in some cases a crystal harmonic. zoom_lift corrects the droop
 * of the average toward the edges.
 */
static void zoom_init(int16_t *window)
{
	const float pi = (float)M_PI, beta = 5.f;
	const int n = ZOOM_TAPS - ZOOM_STEP + 1;
	float h[ZOOM_TAPS] = { 0 };
	float sum = 0;

	for (int i = 0; i < n; i++) {
		const float t = i - (n - 1) / 2.f;
		const float e = t / (n / 2.f);
		const float v = (t ? sinf(pi * t / ZOOM_STEP) / t :
				     pi / ZOOM_STEP) *
				zoom_bessel(beta * sqrtf(1 - e * e));

		for (int k = 0; k < ZOOM_STEP; k++)
			h[i + k] += v;
		sum += v * ZOOM_STEP;
	}
	for (int i = 0; i < ZOOM_TAPS; i++)
		zoom_taps[i] = lrintf(h[i] / sum * (1 << 18));
	for (int i = 0; i < ZOOM_BINS; i++) {
		const float x = pi * (i - ZOOM_BINS / 2) / 1024;

		if (x)
			zoom_lift[i] = lrintf(-40 * log10f(sinf(x) / x));
	}

	zoom_window = window;
	/* Hann window, scaled as in a sweep: equal levels for a tone. */
	for (int i = 0; i < ZOOM_N; i++)
		zoom_window[i] = lrintf((.5f - .5f * cosf(2 * pi * i / ZOOM_N)) *
					32767);
}

/**
 * zoom_sample() - calculate one filtered output sample
 * @ring: bank
 * @mask: bank size - 1
 * @at: position of the first input sample
 * @re: result, I. Full scale is 2^27
 * @im: result, Q
 * @above: the LO is above the segment, mix in the opposite direction
 *
 * The mixer sequence has a period of 4 samples: 1, j, -1, -j, or its conjugate.
 * The spectral inversion of the receiver is corrected, as in add8() in main.c.
 */
static __always_inline void
zoom_sample(const uint32_t *ring, uint32_t mask, uint32_t at, int32_t *re,
	    int32_t *im, bool above)
{
	int32_t r = 0, q = 0;

#define ZOOM_I(x) ((int32_t)((x) << 22) >> 22)
#define ZOOM_Q(x) ((int32_t)((x) << 12) >> 22)
	for (int k = 0; k < ZOOM_TAPS; k += 4) {
		const int16_t *h = zoom_taps + k;
		const uint32_t a = ring[(at + k) & mask];
		const uint32_t b = ring[(at + k + 1) & mask];
		const uint32_t c = ring[(at + k + 2) & mask];
		const uint32_t d = ring[(at + k + 3) & mask];

		if (above) {
			r += h[0] * ZOOM_I(a) + h[1] * ZOOM_Q(b) -
			     h[2] * ZOOM_I(c) - h[3] * ZOOM_Q(d);
			q += h[0] * ZOOM_Q(a) - h[1] * ZOOM_I(b) -
			     h[2] * ZOOM_Q(c) + h[3] * ZOOM_I(d);
		} else {
			r += h[0] * ZOOM_I(a) - h[1] * ZOOM_Q(b) -
			     h[2] * ZOOM_I(c) + h[3] * ZOOM_Q(d);
			q += h[0] * ZOOM_Q(a) + h[1] * ZOOM_I(b) -
			     h[2] * ZOOM_Q(c) - h[3] * ZOOM_I(d);
		}
	}
	*re = r;
	*im = -q;
}

/* Apply the window and scale for the FFT: full scale is 2^29 after it. */
static inline int32_t zoom_scale(int32_t v, int i)
{
	return (int64_t)(v >> 7) * zoom_window[i] >> 15;
}

/*
 * Scaling of the power of a bin, for the same half_db() result for a tone as in
 * a sweep, where full scale is 2^47. The window has only ZOOM_N samples, which
 * reduces the level by 0.1 dB.
 */
#define ZOOM_POWER 11 /* right shift, bits */

#endif /* _ZOOM_H */
