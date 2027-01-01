/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Audio output: sound device or WAV file.
 */
#ifndef _AUDIO_H
#define _AUDIO_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/**
 * struct audio - audio settings and statistics
 * @volume: linear gain, 1: unity
 * @muted: output silence, processing continues
 * @off: a browser plays the sound instead
 * @holes: number of buffer underruns
 * @problem: why there is no output, for the user. NULL: there is one
 */
struct audio {
	float volume;
	bool muted;
	bool off;
	atomic_uint holes;
	const char *_Atomic problem;
};

extern struct audio audio;

bool audio_start(bool keep_trying);
void audio_play(float sample);
void audio_follow_clock(void);
/* Length for output to a pipe, where the header cannot be updated later. */
#define WAV_ENDLESS 0x3fffffff

void wav_header(FILE *f, uint32_t samples);
FILE *wav_stdout(void);
int16_t audio_to_int(float v);

#endif /* _AUDIO_H */
