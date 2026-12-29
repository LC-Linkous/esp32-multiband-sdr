/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * DMR receiver (ETSI TS 102 361-1).
 */
#ifndef _DMR_H
#define _DMR_H

#include <stdint.h>

void dmr_reset(void);
void dmr_feed(const int16_t iq[][2], int n, double middle, double dial);
double dmr_pulse(double t);
int dmr_test(void);

#endif /* _DMR_H */
