/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Voice decoding of DMR calls, requires the external library mbelib-neo.
 */
#ifndef _VOICE_H
#define _VOICE_H

#include <stdbool.h>
#include <stdint.h>

#define VOICE_BITS 216 /* per burst: 60 ms */

void voice_burst(const void *owner, const uint8_t *bit);
void voice_end(const void *owner);
bool voice_sample(float *out);
int voice_test(void);

#endif /* _VOICE_H */
