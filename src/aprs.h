/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * APRS receiver: AX.25 UI frames, 1200 baud AFSK.
 */
#ifndef _APRS_H
#define _APRS_H

#include <stdint.h>

void aprs_reset(void);
void aprs_feed(const int16_t iq[][2], int n, double middle, double dial);
int aprs_test(void);

#endif /* _APRS_H */
