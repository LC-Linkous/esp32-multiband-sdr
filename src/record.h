/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Recording of raw I/Q samples, and decoding of such recordings.
 */
#ifndef _RECORD_H
#define _RECORD_H

#include <stdbool.h>
#include <stdint.h>

#define RECORD_SAMPLES 120 /* per block */

bool record_start(const char *path);
void record_samples(const int16_t iq[][2], double middle, double dial);
void record_finish(void);
int record_play(const char *path, const char *wav);

#endif /* _RECORD_H */
