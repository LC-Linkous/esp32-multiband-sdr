/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * IEEE 802.11 frames: from the hardware decoder at 2.4 GHz, from a software
 * receiver for raw captures at 5 GHz.
 */
#ifndef _WIFI_H
#define _WIFI_H

#include <stdbool.h>
#include <stdint.h>

#include "firmware/main/protocol.h"
#include "packets.h"

#define WIFI_PIECE RAW_SAMPLES /* raw samples at 80 MS/s, 0.2 ms */
#define WIFI_FRAMES 8 /* maximum per capture */

int wifi_channel_mhz(double khz);
bool wifi_packet(const uint8_t *raw, unsigned int *heard,
		 struct packet_entry *out);
int wifi_first_mhz(double khz);
long wifi_lo_khz(int first_mhz);
int wifi_decode(const uint32_t *raw, int first_mhz, struct packet_entry *out);
int wifi_test(void);

#endif /* _WIFI_H */
