/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Dispatch to the decoders for the I/Q stream, common self-test.
 */
#ifndef _DECODERS_H
#define _DECODERS_H

#include <stdint.h>

void decoders_reset(void);
void decoders_feed(const int16_t iq[][2], int n, double middle, double dial);
int decoders_test(void);

#endif /* _DECODERS_H */
