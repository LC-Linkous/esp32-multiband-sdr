/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Packet log, shared by all decoders.
 */
#ifndef _PACKETS_H
#define _PACKETS_H

#include <stdbool.h>
#include <stdint.h>

#include "util.h"

#define PACKETS 2000 /* size of the ring buffer */
#define PACKET_BYTES 160 /* maximum stored per packet */
#define PACKET_TEXT 400

enum { CRC_UNKNOWN = -1, CRC_RIGHT = 1 };

/**
 * struct packet_entry - one packet
 * @at: time of reception, seconds since 1970
 * @khz: center frequency, kHz
 * @kind: protocol, for example "FSK"
 * @info: summary for the user
 * @baud: bit/s, 0: unknown
 * @dev: FSK: deviation from the center to one tone, Hz
 * @snr: SNR in the signal bandwidth, dB, 0: unknown
 * @preamble: FSK: number of preamble bits received
 * @crc: CRC_RIGHT, or CRC_UNKNOWN: not verified
 * @bits: number of valid bits in @data
 * @text: decoded message, valid UTF-8, empty: none
 * @has_place: @lat and @lon are valid
 * @lat: latitude, degrees, north is positive
 * @lon: longitude, degrees, east is positive
 * @data: packet contents, the most significant bit of each byte is first
 */
struct packet_entry {
	double at;
	double khz;
	char kind[12];
	char info[120];
	int baud;
	int dev;
	int snr;
	int preamble;
	int crc;
	int bits;
	char text[PACKET_TEXT];
	bool has_place;
	double lat;
	double lon;
	uint8_t data[PACKET_BYTES];
};

/**
 * struct packet_log - ring buffer of the last packets
 * @n: number of packets ever logged. The newest is @list[(@n - 1) % PACKETS]
 * @list: the packets
 */
struct packet_log {
	unsigned int n;
	struct packet_entry list[PACKETS];
};

extern struct packet_log packet_log;

void packet_set_data(struct packet_entry *p, const uint8_t *data, int n);
void packet_set_text(struct packet_entry *p, const uint8_t *text, int n);
void packet_set_utf16(struct packet_entry *p, const uint8_t *text, int chars,
		      bool little);
void packet_log_add(const struct packet_entry *p);
void packet_log_json(const struct packet_log *log, unsigned int from,
		     struct text *out);

#endif /* _PACKETS_H */
