/* SPDX-License-Identifier: GPL-3.0-only */
/* Antenna switch of the Seeed XIAO ESP32-C6. */
#ifndef _ANTENNA_H
#define _ANTENNA_H

#include <stdbool.h>

void antenna_init(void);
void antenna_select(int which);
bool antenna_found(void);

#endif /* _ANTENNA_H */
