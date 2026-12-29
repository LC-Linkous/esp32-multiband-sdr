/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Generic FSK packet receiver: blind detection, raw bits go to the packet log.
 */
#ifndef _FSK_H
#define _FSK_H

#include <stdint.h>

void fsk_reset(void);
void fsk_feed(const int16_t iq[][2], int n, double middle, double dial);
int fsk_test(void);

#endif /* _FSK_H */
