/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Interface to the board: tuning, sweeps and the sample stream over USB.
 */
#ifndef _BOARD_H
#define _BOARD_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "firmware/main/protocol.h"
#include "firmware/main/tuning.h"
#include "serial.h"
#include "util.h"

#define PORTS_MAX 16
#define IF_KHZ 4000 /* offset of the wanted signal from the LO */

/**
 * struct board - state and settings of the board
 * @fd: USB port, -1: no board
 * @job: JOB_..., operation other than sample streaming
 * @offset: distance of the received center from the tuned frequency, kHz. Keeps
 *	the DC spike at the center away from the signal
 * @hold: keep the LO while the tuned frequency is within the received bandwidth
 * @dc_off: suppress the DC spike
 * @center: center of the received bandwidth, kHz
 * @silent: the tuned frequency is not covered by any range
 * @settling: remaining frames in which a jump of the count is not a loss
 * @pieces: 802.11 frames received by the chip, or raw captures searched
 * @protocol: version reported by the firmware, 0: none, it is too old to do so
 * @search: port or pattern given by the user, NULL: search all ports
 * @port: the port in use, or the last one tried, empty if there is none
 * @build: source version of the firmware, empty if unknown
 * @features: FEATURE_... of the board
 * @restart: reason of the last restart of the board, empty if unknown
 * @receiver: "ok", or why the receiver of the board did not start, or empty
 * @health: complete report of the board, JSON, or empty
 * @antenna: ANTENNA_..., selected antenna
 * @antenna_set: @antenna was chosen by the user
 * @antenna_force: use the switch even if the board does not report one
 * @problem: why no board was found, without quotes and backslashes, or empty
 * @busy: share of the time in which the program does not wait for the board
 * @other: board_read() has processed data other than samples
 */
struct board {
	int fd;
	int job;
	double offset;
	bool hold;
	bool dc_off;
	double center;
	bool silent;
	int settling;
	unsigned int pieces;
	int protocol;
	const char *search;
	struct serial_port port;
	char build[32];
	int features;
	char restart[24];
	char receiver[80];
	char health[500];
	int antenna;
	bool antenna_set;
	bool antenna_force;
	char problem[200];
	double busy;
	bool other;
};

/**
 * struct sweep - settings and result of a sweep
 * @on: sweep is active
 * @from: lower limit, MHz
 * @to: upper limit, MHz
 * @looks: captures per section
 * @zoom: center of a narrow segment to measure instead, kHz, 0: none
 * @fine: capture the segment at 16 MS/s instead of 80 MS/s
 * @center: actual center of the segment, kHz
 * @count: completed sweeps
 * @mhz: current position, MHz
 * @level: 0.5 dB, sections of all ranges in sequence. With @zoom, the first
 *	ZOOM_LEVELS values are the segment
 */
struct sweep {
	bool on;
	int from;
	int to;
	int looks;
	double zoom;
	bool fine;
	double center;
	unsigned int count;
	int mhz;
	uint8_t level[HOPS * HOP_LEVELS];
};

extern struct board board;
extern struct sweep sweep;
extern atomic_bool quit;
extern atomic_bool board_cancel; /* end a search in progress */

bool in_range(double khz);
bool board_find(const char *only, double khz, int gain);
void board_close(void);
void board_stop(void);
struct frame *board_read(int ms);
void board_tune(double khz, int gain);
void board_retune(void);
bool board_tuned(void);
void board_restart_dc(void);
double board_behind(void);
void board_skip(void);
bool board_has_antennas(void);
void board_select_antenna(void);
void job_start(double khz, int gain);
void job_next(void);
bool sweep_part(int range, int from, int to, int *a, int *b);
double zoom_bin_khz(bool fine);
void sweep_start(int gain, double ppm);

#endif /* _BOARD_H */
