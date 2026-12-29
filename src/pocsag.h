/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * POCSAG receiver (ITU-R M.584).
 */
#ifndef _POCSAG_H
#define _POCSAG_H

#include <stdint.h>

void pocsag_reset(void);
void pocsag_feed(const int16_t iq[][2], int n, double middle, double dial);
int pocsag_test(void);

#endif /* _POCSAG_H */
