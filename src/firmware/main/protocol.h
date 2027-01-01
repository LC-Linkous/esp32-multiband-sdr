/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Data sent over USB. Used by the firmware and by the host program.
 *
 * Commands to the board are lines of text, see ../../README.md. Replies are the
 * structs below, struct packet in nets.h, struct piece in pulses.h, and raw
 * captures: RAW_MAGIC, then RAW_SAMPLES words in the format of the capture
 * unit. All data is little endian.
 *
 * The size of a reply must not be a multiple of 64 bytes: after a full USB
 * packet, the host waits for further data.
 */
#ifndef _PROTOCOL_H
#define _PROTOCOL_H

#include <assert.h>
#include <stdint.h>

/*
 * Version of the commands and replies. Increment it with every change after
 * which firmware and host program of different versions do not work together.
 */
#define PROTOCOL 1

#define VERSION_MAGIC 0x31524556 /* "VER1" */
#define FRAME_MAGIC 0x31524453 /* "SDR1" */
#define SWEEP_MAGIC 0x31505753 /* "SWP1" */
#define ZOOM_MAGIC 0x314d4f5a /* "ZOM1" */
#define PIECE_MAGIC 0x31534441 /* "ADS1", see pulses.h */
#define PACKET_MAGIC 0x31544b50 /* "PKT1", see nets.h */
#define RAW_MAGIC 0x31574152 /* "RAW1" */

#define FRAME 120 /* samples */
#define HOP_LEVELS 256 /* per section of a sweep, 20 MHz */
#define ZOOM_LEVELS 640 /* per narrow segment */
#define RAW_SAMPLES 16384 /* per raw capture */

/* Parameter of the command B. */
enum { ANTENNA_ONBOARD, ANTENNA_CONNECTOR, ANTENNA_OFF, ANTENNAS };

/* Flags in struct version. */
#define FEATURE_ANTENNA 1 /* the board has an antenna switch */
#define FEATURE_HEALTH 2 /* the command XW_HEALTH? exists, see health.c */

/**
 * struct version - reply to the command V
 * @magic: VERSION_MAGIC
 * @protocol: PROTOCOL of the firmware
 * @features: FEATURE_..., 0 in firmware from before these existed
 * @build: version of the source, from git describe, terminated by 0
 *
 * The layout of this struct must never change, so that all versions can read it. Firmware
 * without the command V does not reply.
 */
struct version {
	uint32_t magic;
	uint16_t protocol;
	uint16_t features;
	char build[32];
};

/**
 * struct frame - block of the sample stream
 * @magic: FRAME_MAGIC
 * @count: index of the sample following the last one in this frame
 * @load: CPU load, percent
 * @gain: gain index in use
 * @gaps: discontinuities in the capture since the start
 * @lost: frames dropped since the start because the USB queue was full
 * @iq: samples at 100 kS/s, I and Q
 * @word: the same, I in the low half
 */
struct frame {
	uint32_t magic;
	uint32_t count;
	uint8_t load;
	uint8_t gain;
	uint8_t gaps;
	uint8_t lost;
	union {
		int16_t iq[FRAME][2];
		uint32_t word[FRAME];
	};
};

/**
 * struct sweep_frame - levels of one sweep section
 * @magic: SWEEP_MAGIC
 * @mhz: lower edge of the section, MHz. The width is HOP, see tuning.h
 * @gain: gain index in use
 * @zero: unused
 * @level: level per bin, 0.5 dB
 */
struct sweep_frame {
	uint32_t magic;
	uint16_t mhz;
	uint8_t gain;
	uint8_t zero;
	uint8_t level[HOP_LEVELS];
};

/**
 * struct zoom_frame - levels of a narrow segment
 * @magic: ZOOM_MAGIC
 * @pll: PLL frequency of the first LO setting in use, kHz
 * @fine: 1 if captured at 16 MS/s, 0 at 80 MS/s
 * @gain: gain index in use
 * @zero: unused
 * @level: level per bin, 0.5 dB, ascending frequency. Descending for negative
 *	LO ratios
 */
struct zoom_frame {
	uint32_t magic;
	uint32_t pll;
	uint8_t fine;
	uint8_t gain;
	uint16_t zero;
	uint8_t level[ZOOM_LEVELS];
};

static_assert(sizeof(struct version) == 40, "size in the protocol");
static_assert(sizeof(struct frame) == 492, "size in the protocol");
static_assert(sizeof(struct sweep_frame) == 264, "size in the protocol");
static_assert(sizeof(struct zoom_frame) == 652, "size in the protocol");

#endif /* _PROTOCOL_H */
