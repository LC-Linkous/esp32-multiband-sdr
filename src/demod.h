/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Demodulator: 100 kS/s I/Q in, 48 kHz audio out.
 */
#ifndef _DEMOD_H
#define _DEMOD_H

#include <complex.h>
#include <stdbool.h>

#define FS 100000 /* I/Q samples per second from the board */
#define AUDIO 48000 /* audio samples per second */

#define DEMOD_TAPS 401
#define RESAMPLE_TAPS 32 /* input samples per output sample */
#define RESAMPLE_STEPS 256 /* positions between two input samples */

#define SQUELCH_OFF -200 /* dB, below any level */

enum { AM, FM, NFM, USB, LSB, CW, MODES };

/**
 * struct demod - state of the demodulator
 * @h: channel filter, complex because the SSB passband is one-sided
 * @x: last input samples, stored twice for contiguous access
 * @prev: last filtered sample
 * @mode: AM ... CW
 * @width: filter bandwidth, Hz
 * @turn: frequency shift, cycles per input sample
 * @phase: phase of the frequency shift, cycles
 * @at: write index into @x
 * @dc: AM: carrier amplitude
 * @gain: AGC gain
 * @power: smoothed signal power after the channel filter
 * @deemph: state of the FM deemphasis
 * @voice: state of the additional NFM low-pass
 * @squelch: output is muted below this level, dB
 * @squelch_auto: @squelch follows the noise, see demod_follow_noise()
 * @audio: last demodulated samples, stored twice like @x
 * @resample: polyphase filter, one row per position between two input samples
 * @audio_at: write index into @audio
 * @rt: time until the next output sample, in input samples
 * @rstep: input samples per output sample, adjusted by audio_follow_clock()
 */
struct demod {
	float complex h[DEMOD_TAPS];
	float complex x[2 * DEMOD_TAPS];
	float complex prev;
	int mode;
	int width;
	double turn;
	double phase;
	int at;
	float dc;
	float gain;
	float power;
	float deemph;
	float voice;
	float squelch;
	bool squelch_auto;
	float audio[2 * RESAMPLE_TAPS];
	float resample[RESAMPLE_STEPS + 1][RESAMPLE_TAPS];
	int audio_at;
	double rt;
	double rstep;
};

struct width_limits {
	int min;
	int max;
};

extern struct demod demod;
extern const char *const mode_names[MODES];
extern const struct width_limits width_limits[MODES];

double kaiser(double u);
int mode_by_name(const char *name);
void demod_init(void);
void demod_set_mode(int mode);
void demod_set_width(int width);
void demod_set_squelch(int how);
void demod_follow_noise(float noise);
float demod_level(void);
bool demod_sample(float complex s, float *out);
int demod_test(void);

#endif /* _DEMOD_H */
