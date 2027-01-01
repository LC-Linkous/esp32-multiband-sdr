/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Recordings that the user starts on the page: sound as WAV, raw I/Q samples as
 * SigMF archive.
 */
#ifndef _KEEP_H
#define _KEEP_H

#include <stdbool.h>
#include <stdint.h>

enum { KEEP_SOUND, KEEP_IQ, KEEPS };

/**
 * struct keep_status - one recording, for the page
 * @on: in progress
 * @seconds: duration of the recorded signal
 * @bytes: size of the file
 * @name: file name, also after the end. Empty: none yet
 * @problem: why it could not start, or ended by itself. Empty: none
 */
struct keep_status {
	bool on;
	double seconds;
	double bytes;
	char name[80];
	char problem[160];
};

void keep_start(int kind, const char *dir, double khz, const char *mode);
void keep_stop(int kind);
void keep_sound(int16_t v);
void keep_iq(const int16_t iq[][2], int n, double center, double dial);
void keep_check(void);
struct keep_status keep_status(int kind);

#endif /* _KEEP_H */
