/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Scan for Wi-Fi networks and Bluetooth LE devices, channel occupancy.
 */
#ifndef _NETSCAN_H
#define _NETSCAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "util.h"

/* Operating modes other than streaming. 2, 4 and 8 can be combined. */
enum {
	JOB_NONE = 0,
	JOB_AIR = 1,
	JOB_WIFI = 2,
	JOB_WIFI5 = 4,
	JOB_BLE = 8,
	JOB_FRAMES = 16, /* see wifi.h */
};

struct netscan;

extern const size_t netscan_packet_size;

void netscan_receive(const uint8_t *raw, double now);
void netscan_levels(int mhz, const uint8_t *level);
void netscan_restart(void);
void netscan_forget_levels(void);
bool netscan_due(double now);
void netscan_command(int job, double now, struct text *out);
int netscan_mhz(void);
int netscan_count(bool ble);
struct netscan *netscan_copy(void);
void netscan_json(const struct netscan *net, double now, struct text *out);

#endif /* _NETSCAN_H */
