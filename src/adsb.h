/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Mode S and ADS-B decoder for 1090 MHz.
 */
#ifndef _ADSB_H
#define _ADSB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util.h"

#define ADSB_KHZ 1090000

/**
 * struct adsb_status - status of the board, from the last piece
 * @load: CPU load, percent
 * @gaps: number of interruptions of the sampling
 * @lost: number of pieces dropped because the USB queue was full
 */
struct adsb_status {
	int load;
	int gaps;
	int lost;
};

struct adsb;

extern struct adsb_status adsb_status;
extern const size_t adsb_piece_size;

void adsb_receive(const uint8_t *raw, double now);
void adsb_print_new(void);
void adsb_print_status(void);
struct adsb *adsb_copy(void);
void adsb_json(const struct adsb *a, double now, struct text *out);
int adsb_test(void);

#endif /* _ADSB_H */
