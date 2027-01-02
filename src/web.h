/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * HTTP server for the web page, and the state shared with the main loop.
 */
#ifndef _WEB_H
#define _WEB_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "board.h"
#include "keep.h"

#define SPECTRUM 512 /* bins over 100 kHz */

/**
 * struct settings - settings controlled by the web page
 * @khz: tuned frequency, kHz
 * @mode: AM ... CW
 * @gain: gain index, 0 to 79, -1: automatic
 * @vol: volume, percent
 * @sql: squelch, see demod_set_squelch()
 * @scan: sweep enabled, instead of reception
 * @from: start of the sweep, MHz
 * @to: end of the sweep, MHz
 * @looks: captures per section of the sweep
 * @zoom: center of a narrow span, kHz, 0: none, see struct sweep
 * @fine: finer resolution of a narrow span, see struct sweep
 * @mute: audio muted
 * @width: channel filter bandwidth, Hz
 * @job: JOB_...
 * @offset: LO offset, kHz, see struct board
 * @hold: keep the LO while tuning, see struct board
 * @dc: DC notch enabled
 * @antenna: ANTENNA_...
 * @ppm: correction of the crystal, 0.01 ppm
 * @speaker: the program plays the sound, 0: a browser does, see web_sound()
 */
struct settings {
	double khz;
	int mode;
	int gain;
	int vol;
	int sql;
	int scan;
	int from;
	int to;
	int looks;
	int zoom;
	int fine;
	int mute;
	int width;
	int job;
	int offset;
	int hold;
	int dc;
	int antenna;
	int ppm;
	int speaker;
};

/* Flags for changed settings. */
enum {
	SET_KHZ = 1 << 0,
	SET_MODE = 1 << 1,
	SET_GAIN = 1 << 2,
	SET_VOL = 1 << 3,
	SET_SQL = 1 << 4,
	SET_SCAN = 1 << 5,
	SET_MUTE = 1 << 6,
	SET_WIDTH = 1 << 7,
	SET_JOB = 1 << 8,
	SET_OFFSET = 1 << 9,
	SET_HOLD = 1 << 10,
	SET_DC = 1 << 11,
	SET_PPM = 1 << 12,
	SET_ANTENNA = 1 << 13,
	SET_SPEAKER = 1 << 14,
	SET_CRYSTAL = 1 << 15,
};

/* Requests to start and stop recordings, bits in @record of struct web. */
enum { RECORD_START = 1, RECORD_STOP = 2 };

/* Requests to connect, see struct web. */
enum { LINK_NONE, LINK_ON, LINK_OFF };

/**
 * struct web - state shared between the main loop and the server threads
 * @set: settings, pending or in use
 * @changed: SET_... flags of the pending settings
 * @ppm: crystal correction set by an rtl_tcp client, ppm
 * @record: RECORD_..., pending request for each kind of recording
 * @keep: recordings
 * @link: LINK_..., pending request to connect or to disconnect
 * @want: port for LINK_ON, empty: any
 * @parked: disconnected by the user, no board is searched
 * @port: see struct board
 * @build: version of the firmware
 * @board: a board is connected
 * @match: its firmware has the protocol version of this program
 * @problem: why there is no board, see struct board
 * @antennas: the antenna can be selected
 * @antenna_set: it was chosen by the user, see struct board
 * @cpu: CPU load of the board, percent
 * @gaps: interruptions of the sampling on the board
 * @lost: samples lost in transfer
 * @unsent: those of them that the board could not send in time
 * @skipped: those of them that the program skipped, as it was too slow
 * @quiet: the squelch mutes the sound
 * @busy: share of the time in which the program is busy
 * @behind: delay of the program, s
 * @db: level within the channel filter, dB relative to 1 LSB
 * @center: center frequency of @spec, kHz
 * @spec: spectrum in dB relative to 1 LSB, ascending frequency
 * @sweeps: number of completed sweeps
 * @hop: start of the latest section of the sweep, MHz
 * @zoomed: center frequency of the narrow span, kHz
 * @pieces: see struct board
 * @gain_used: gain index in use, also with automatic gain
 * @tcp: an rtl_tcp client is connected
 * @sound_problem: why there is no audio output, NULL: there is one
 * @silent: the tuned frequency is outside all ranges
 * @wide: levels of the sweep, see struct sweep
 */
struct web {
	struct settings set;
	unsigned int changed;
	double ppm;
	unsigned int pieces;
	int gain_used;
	int record[KEEPS];
	struct keep_status keep[KEEPS];
	int link;
	char want[SERIAL_PATH];
	bool parked;
	struct serial_port port;
	char build[sizeof(((struct board *)0)->build)];
	bool board;
	bool match;
	char problem[sizeof(((struct board *)0)->problem)];
	bool antennas;
	bool antenna_set;
	int cpu;
	int gaps;
	unsigned int lost;
	unsigned int unsent;
	unsigned int skipped;
	bool quiet;
	double busy;
	double behind;
	double db;
	double center;
	float spec[SPECTRUM];
	unsigned int sweeps;
	int hop;
	double zoomed;
	bool tcp;
	bool silent;
	uint8_t wide[HOPS * HOP_LEVELS];
	const char *sound_problem;
};

/*
 * Protects @web and the data collected by the decoders: aircraft, networks and
 * packets. The server threads access no other shared state.
 */
extern pthread_mutex_t web_lock;
extern struct web web;

const char *web_program_dir(void);
void web_sound(const int16_t *data, int n);
bool web_start(int port, bool everyone);
void spectrum_reset(void);
float spectrum_noise(void);
void spectrum_feed(const int16_t iq[][2], int n);
int spectrum_snr(double off, double half);

#endif /* _WEB_H */
