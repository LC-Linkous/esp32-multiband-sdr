// SPDX-License-Identifier: GPL-3.0-only
/*
 * Voice decoding of DMR calls, requires the external library mbelib-neo.
 *
 * A burst has three AMBE+2 frames of 72 bits, 20 ms of speech each. Without
 * HAVE_MBELIB, which is set at build time, the functions are stubs. See
 * README.md.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "demod.h"
#include "util.h"
#include "voice.h"

#define FRAMES 3
#define FRAME_BITS 72
#define ROWS 4
#define COLS 24

/* Bits per codeword: Golay (24,12), Golay (23,12) and two uncoded rows. */
static const int row_bits[ROWS] = { 24, 23, 11, 14 };

/**
 * unpack_frame() - deinterleave a voice frame
 * @bit: 72 bits, as received
 * @frame: one row per codeword, last bit first
 */
static void unpack_frame(const uint8_t *bit, char frame[ROWS][COLS])
{
	int i, place, row;

	memset(frame, 0, ROWS * COLS);
	for (i = 0; i < FRAME_BITS; i++) {
		/* The dibits alternate between two halves of 36 bits. */
		place = i / 4 + (i / 2 % 2) * 36 + (i % 2) * 18;
		for (row = 0; place >= row_bits[row]; row++)
			place -= row_bits[row];
		frame[row][row_bits[row] - 1 - place] = bit[i];
	}
}

/* Verify that the deinterleaver is a permutation. Return: 1 on failure. */
int voice_test(void)
{
	uint8_t bit[FRAME_BITS];
	char frame[ROWS][COLS];
	int seen[ROWS][COLS] = { { 0 } };
	int i, k, bad = 0;

	for (i = 0; i < FRAME_BITS; i++) {
		memset(bit, 0, sizeof(bit));
		bit[i] = 1;
		unpack_frame(bit, frame);
		for (k = 0; k < ROWS * COLS; k++)
			seen[k / COLS][k % COLS] += frame[k / COLS][k % COLS];
	}
	for (k = 0; k < ROWS * COLS; k++)
		bad += seen[k / COLS][k % COLS] !=
		       (k % COLS < row_bits[k / COLS]);
	printf("%s DMR: voice deinterleaver\n", bad ? "FAIL" : "ok  ");
	return bad != 0;
}

#ifdef HAVE_MBELIB

#include <mbelib-neo/mbelib.h>

#define FRAME_SAMPLES 160 /* 20 ms at 8 kHz */
#define UP 6 /* interpolation factor, 8 to 48 kHz */
#define TAPS 16 /* input samples per output sample */

#define SCALE (7 / 32768.f) /* full scale of the library to 1.0 */
#define LOUD .5f /* target peak level of the AGC */
#define GAIN_MAX 60 /* linear, for low microphone levels */
#define FALL .985f /* decay of the peak level per frame of 20 ms */

#define RING 32768 /* samples at 48 kHz */
#define STOCK (AUDIO / 1000 * 130) /* prebuffer: 130 ms, i.e. two bursts */

/**
 * struct voice - state of the voice output
 * @owner: call being played. Only one of two simultaneous calls is played
 * @now: library state, current frame
 * @before: library state, previous frame
 * @smooth: library state, previous frame after enhancement
 * @peak: peak level with slow decay
 * @gain: current AGC gain
 * @last: last samples at 8 kHz, newest first
 * @ring: output buffer
 * @head: number of samples written
 * @tail: number of samples played
 * @playing: prebuffer was filled
 */
static struct {
	const void *owner;
	mbe_parms now;
	mbe_parms before;
	mbe_parms smooth;
	float peak;
	float gain;
	float last[TAPS];
	float ring[RING];
	unsigned int head;
	unsigned int tail;
	bool playing;
} voice;

/* Interpolate from 8 to 48 kHz with a windowed sinc filter. */
static void put_sample(float v)
{
	static float h[UP * TAPS];
	const double half = UP * TAPS / 2.;
	double t;
	float sum;
	int i, k;

	if (!h[UP * TAPS / 2]) {
		for (i = 0; i < UP * TAPS; i++) {
			t = (i + .5 - half) / UP;
			h[i] = sin(M_PI * t) / (M_PI * t) *
			       kaiser((i + .5 - half) / half);
		}
	}
	memmove(voice.last + 1, voice.last, sizeof(v) * (TAPS - 1));
	voice.last[0] = v;
	for (k = 0; k < UP; k++) {
		sum = 0;
		for (i = 0; i < TAPS; i++)
			sum += voice.last[i] * h[i * UP + k];
		if (voice.head - voice.tail < RING)
			voice.ring[voice.head++ % RING] = sum;
	}
}

/* AGC. The gain is ramped over 5 ms to prevent clicks. */
static void put_frame(const float *out)
{
	const float before = voice.gain;
	float want, glide;
	int i;

	voice.peak *= FALL;
	for (i = 0; i < FRAME_SAMPLES; i++)
		voice.peak = fmaxf(voice.peak, fabsf(out[i] * SCALE));
	want = fminf(LOUD / fmaxf(voice.peak, .001f), GAIN_MAX);
	/* Fast attack, slow release. */
	voice.gain = want < before ? want : before + (want - before) * .1f;
	for (i = 0; i < FRAME_SAMPLES; i++) {
		glide = before + (voice.gain - before) * fminf(1, i / 40.f);
		put_sample(out[i] * SCALE * glide);
	}
}

/**
 * voice_burst() - decode one burst, 60 ms of speech
 * @owner: call, ignored while another call is being played
 * @bit: VOICE_BITS bits
 */
void voice_burst(const void *owner, const uint8_t *bit)
{
	float out[FRAME_SAMPLES];
	char frame[ROWS][COLS], data[49];
	const char (*rows)[COLS] = (const char (*)[COLS])frame;
	int i, errors;

	if (!voice.owner) {
		voice.owner = owner;
		mbe_initMbeParms(&voice.now, &voice.before, &voice.smooth);
		voice.peak = LOUD / 20;
		voice.gain = 20;
	}
	if (voice.owner != owner)
		return;
	for (i = 0; i < FRAMES; i++) {
		unpack_frame(bit + i * FRAME_BITS, frame);
		errors = mbe_processAmbe3600x2450Framef(out, NULL, rows, data,
							&voice.now,
							&voice.before,
							&voice.smooth);
		if (errors < 0)
			memset(out, 0, sizeof(out));
		put_frame(out);
	}
}

/* End of a call. Samples remaining in the ring are still played. */
void voice_end(const void *owner)
{
	if (voice.owner == owner)
		voice.owner = NULL;
}

/**
 * voice_sample() - read one output sample
 * @out: sample, 48 kHz
 *
 * Return: false if no sample is available or the prebuffer is not filled.
 */
bool voice_sample(float *out)
{
	const unsigned int have = voice.head - voice.tail;

	if (!have)
		voice.playing = false;
	else if (have >= STOCK || !voice.owner)
		voice.playing = true;
	if (!voice.playing)
		return false;
	*out = voice.ring[voice.tail++ % RING];
	return true;
}

#else

void voice_burst(const void *owner, const uint8_t *bit)
{
}

void voice_end(const void *owner)
{
}

bool voice_sample(float *out)
{
	return false;
}

#endif /* HAVE_MBELIB */
