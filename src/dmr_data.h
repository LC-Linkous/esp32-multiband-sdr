/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * DMR packet data: text messages and positions.
 */
#ifndef _DMR_DATA_H
#define _DMR_DATA_H

#include <stdbool.h>
#include <stdint.h>

#include "packets.h"

/* Data types, from the slot type field. */
enum {
	DMR_PI_HEADER = 0,
	DMR_LC_HEADER = 1,
	DMR_TERMINATOR = 2,
	DMR_CSBK = 3,
	DMR_DATA_HEADER = 6,
	DMR_RATE_12 = 7,
	DMR_RATE_34 = 8,
	DMR_IDLE = 9,
	DMR_RATE_1 = 10,
	DMR_SINGLE_BLOCK = 11,
};

#define DMR_BLOCKS 128
#define DMR_BLOCK_MAX 24 /* bytes */

/**
 * struct dmr_data - data packet being received
 * @on: header was received
 * @entry: log entry
 * @header: data header
 * @left: number of outstanding blocks
 * @last: serial number of the last confirmed data block, -1: none
 * @bad: a block is missing or a check failed
 * @data: concatenated blocks
 * @n: length of @data, bytes
 */
struct dmr_data {
	bool on;
	struct packet_entry entry;
	uint8_t header[12];
	int left;
	int last;
	bool bad;
	uint8_t data[DMR_BLOCKS * DMR_BLOCK_MAX];
	int n;
};

bool dmr_lip(struct packet_entry *p, const uint8_t *data, int n, int at);
void dmr_data_header(struct dmr_data *d, const uint8_t *header,
		     const struct packet_entry *entry);
void dmr_data_block(struct dmr_data *d, int type, const uint8_t *block,
		    bool ok);
void dmr_data_end(struct dmr_data *d);

#endif /* _DMR_DATA_H */
