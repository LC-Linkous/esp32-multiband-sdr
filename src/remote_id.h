/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Decoder for drone Remote ID according to ASTM F3411 and ASD-STAN EN 4709-002.
 */
#ifndef _REMOTE_ID_H
#define _REMOTE_ID_H

#include <stdbool.h>
#include <stdint.h>

#include "packets.h"

bool remote_id_frame(const uint8_t *d, int n, struct packet_entry *out);
bool remote_id_packet(const uint8_t *raw, struct packet_entry *out);
int remote_id_test(void);

#endif /* _REMOTE_ID_H */
