/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Reception of 802.11 frames and Bluetooth LE advertisements through the
 * decoders of the chip. Receive only. The packet format is shared with the host
 * program.
 */
#ifndef _NETS_H
#define _NETS_H

#include <stdbool.h>
#include <stdint.h>

#define PACKET_MAGIC 0x31544b50 /* "PKT1" */

/* PACKET_TURN: end of the turn on this channel. */
enum { PACKET_TURN, PACKET_WIFI, PACKET_BLE, PACKET_FRAME };

/* Bytes transferred of a data frame: MAC header only, no payload. */
#define PACKET_DATA_HEAD 24

/**
 * struct packet - received packet, USB format
 * @magic: PACKET_MAGIC
 * @mhz: channel frequency, MHz, 0 for Bluetooth LE
 * @len: used bytes of @data. PACKET_FRAME: frame length without FCS, may exceed
 *	the size of @data
 * @kind: PACKET_TURN, PACKET_WIFI: beacon or probe response, PACKET_BLE, or
 *	PACKET_FRAME: any 802.11 frame
 * @rssi: signal strength, dBm
 * @more: PACKET_TURN: number of packets received. PACKET_BLE: address type.
 *	PACKET_FRAME: rate in bits 0-7, PHY format from bit 8, both as encoded
 *	by the chip
 * @data: 802.11: frame. Bluetooth LE: address, then advertising data
 *
 * The size must not be a multiple of 64 bytes: after a full USB packet, the
 * host waits for further data.
 */
struct packet {
	uint32_t magic;
	uint16_t mhz;
	uint16_t len;
	uint8_t kind;
	int8_t rssi;
	uint16_t more;
	uint8_t data[248];
};

/* Packets received since the last nets_turn(). */
extern unsigned int nets_heard;

void nets_wifi(bool on);
void nets_frames(void);
bool nets_ble(bool on);
void nets_turn(unsigned int mhz);
bool nets_get(struct packet *p, int ms);

#endif /* _NETS_H */
