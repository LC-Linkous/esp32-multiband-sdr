// SPDX-License-Identifier: GPL-3.0-only
/*
 * Host program: options, keyboard and main loop.
 *
 * Tunes the Wi-Fi receiver of the ESP32-C6 over USB, demodulates AM, FM, NFM,
 * USB, LSB and CW, and outputs 48 kHz audio. Built and started by ./run.
 *
 * The main loop applies settings from the web page and the keyboard, reads
 * samples from the board and generates audio. The web server, the rtl_tcp
 * server and the audio device run in separate threads.
 */
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <conio.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/ioctl.h>
#include <termios.h>
#endif

#include "adsb.h"
#include "audio.h"
#include "board.h"
#include "crystal.h"
#include "decoders.h"
#include "demod.h"
#include "diagnose.h"
#include "flash.h"
#include "folder.h"
#include "netscan.h"
#include "packets.h"
#include "record.h"
#include "regsearch.h"
#include "rtl_tcp.h"
#include "util.h"
#include "voice.h"
#include "web.h"

#define GAIN_MAX 79
#define CRYSTAL_MHZ 2440 /* harmonic of the 40 MHz crystal, constant carrier */
#define CW_TONE_KHZ .7

/* The board is considered disconnected after more consecutive read timeouts. */
#define SILENT_MAX 15
#define DISCONNECTED "\nboard disconnected\n"

/**
 * struct options - command line options
 * @mhz: initial frequency, MHz, 0: not given
 * @mode: AM ... CW, -1: not given
 * @web: serve the web page
 * @adsb: ADS-B in the terminal
 * @diagnose: check the board and write a report
 * @flash: write the firmware to the board
 * @firmware: the file for it, NULL: the newest one
 * @registers: search for LO ratios and write a report
 * @seconds: run time, s, 0: unlimited
 * @wav: write audio to this WAV file instead of the audio device, "-": stdout
 * @record: write raw I/Q samples to this file
 * @play: decode this recording, without a board
 * @web_port: TCP port of the web page
 * @rtl_port: TCP port of the rtl_tcp server
 * @everyone: accept connections from the network
 */
struct options {
	double mhz;
	int mode;
	bool web;
	bool adsb;
	bool diagnose;
	bool registers;
	bool flash;
	const char *firmware;
	double seconds;
	const char *wav;
	const char *record;
	const char *play;
	int web_port;
	int rtl_port;
	bool everyone;
};

/**
 * struct radio - state of the main loop
 * @khz: tuned frequency, kHz
 * @ppm: crystal error, ppm, positive: frequency too high
 * @ppm_given: from the command line, not from crystal.txt
 * @gain: gain index, 0 to GAIN_MAX, -1: automatic
 * @step: tuning step of the arrow keys, index into steps_khz
 * @start: start time of the loop, s, see seconds_now()
 * @searched: time of the last search for the board, s after @start, -1: none
 * @told: time of the last publish(), s after @start
 * @shown: time of the last terminal update, s after @start
 * @wanted: port selected on the page, empty: any
 * @parked: disconnected on the page, until it connects again
 * @silent: consecutive read timeouts
 * @gone: terminated because the board was disconnected
 * @expect: expected sample count of the next frame, 0: unknown
 * @missing: samples lost in transfer
 * @skipped: those of them that the program skipped, as it was too slow
 * @unsent: those of them that the board could not send, as nobody read them
 * @unsent_count: @lost of the last frame
 * @load_max: maximum CPU load of the board, percent
 * @sound: the audio device is in use
 * @wav: output file, or NULL
 * @written: number of samples written to @wav
 * @failed: writing to @wav has failed
 */
struct radio {
	double khz;
	double ppm;
	bool ppm_given;
	int gain;
	int step;
	double start;
	double searched;
	double told;
	double shown;
	char wanted[SERIAL_PATH];
	bool parked;
	int silent;
	bool gone;
	uint32_t expect;
	uint32_t missing;
	uint32_t skipped;
	uint32_t unsent;
	uint8_t unsent_count;
	int load_max;
	bool sound;
	FILE *wav;
	uint32_t written;
	bool failed;
};

static const double steps_khz[] = { .01, .1, 1, 5, 12.5, 100, 1000, 5000 };

static struct options opt = {
	.mode = -1,
	.web_port = 8073,
	.rtl_port = 1234,
};

static struct radio radio = {
	.gain = -1,
	.step = 3,
	.searched = -1,
	.told = -1,
};

atomic_bool quit;

#ifndef _WIN32
static struct termios terminal_before;
#endif
static bool have_keys;

/*
 * Tuning
 */

/* Frequency to request from the board in order to receive @radio.khz, kHz. */
static double corrected_dial(void)
{
	double khz = radio.khz;

	/* CW: a carrier at the tuned frequency yields a tone of 700 Hz. */
	if (demod.mode == CW)
		khz -= CW_TONE_KHZ;
	return khz * (1 - radio.ppm / 1e6);
}

/* Center frequency of the received samples, corrected for @radio.ppm, kHz. */
static double true_center(void)
{
	if (board.silent)
		return radio.khz;
	return board.center / (1 - radio.ppm / 1e6);
}

static void tune(void)
{
	board_tune(corrected_dial(), radio.gain);
}

/* Repeat the current operation with the present settings. */
static void restart(void)
{
	if (sweep.on)
		sweep_start(radio.gain, radio.ppm);
	else if (board.job)
		job_start(radio.khz, radio.gain);
	else
		tune();
}

/*
 * Web page
 */

/* Return: the settings in use. */
static struct settings current_settings(void)
{
	return (struct settings){
		.khz = radio.khz,
		.mode = demod.mode,
		.gain = radio.gain,
		.vol = lround(audio.volume * 100),
		.sql = demod.squelch_auto	     ? 2 :
		       demod.squelch > SQUELCH_OFF ? 1 :
						     0,
		.scan = sweep.on,
		.from = sweep.from,
		.to = sweep.to,
		.looks = sweep.looks,
		.zoom = lrint(sweep.zoom),
		.fine = sweep.fine,
		.mute = audio.muted,
		.width = demod.width,
		.job = board.job,
		.offset = lrint(board.offset),
		.hold = board.hold,
		.dc = board.dc_off,
		.antenna = board.antenna,
		.ppm = lround(radio.ppm * 100),
		.speaker = !audio.off,
	};
}

/* Apply settings that do not affect the board. */
static void apply_sound(const struct settings *s, unsigned int changed)
{
	const struct width_limits *limits;

	if (changed & SET_MODE && s->mode != demod.mode)
		demod_set_mode(s->mode);
	if (changed & SET_WIDTH) {
		limits = &width_limits[demod.mode];
		demod_set_width(clamp(s->width, limits->min, limits->max));
	}
	if (changed & SET_VOL)
		audio.volume = s->vol / 100.f;
	if (changed & SET_SQL)
		demod_set_squelch(s->sql);
	if (changed & SET_MUTE)
		audio.muted = s->mute;
	if (changed & SET_SPEAKER)
		audio.off = !s->speaker;
}

/* Apply settings that affect the board, see order_board(). */
static void apply_tuning(const struct settings *s, unsigned int changed)
{
	if (changed & SET_KHZ)
		radio.khz = s->khz;
	if (changed & SET_GAIN)
		radio.gain = s->gain;
	if (changed & SET_PPM)
		radio.ppm = web.ppm;
	if (changed & SET_CRYSTAL) {
		radio.ppm = s->ppm / 100.;
		if (!crystal_save(web_program_dir(), board.port.id, radio.ppm))
			fputs("\ncannot write crystal.txt, the correction is lost at the end\n",
			      stderr);
	}
	if (changed & SET_OFFSET) {
		board.offset = s->offset;
		/* Moves the LO even if @board.hold is set. */
		board_retune();
	}
	if (changed & SET_HOLD)
		board.hold = s->hold;
	if (changed & SET_DC) {
		board.dc_off = s->dc;
		board_restart_dc();
	}
	if (changed & SET_ANTENNA) {
		board.antenna = s->antenna;
		board.antenna_set = true;
		board_select_antenna();
	}
	if (changed & SET_SCAN) {
		sweep.on = s->scan;
		sweep.from = s->from;
		sweep.to = s->to;
		sweep.looks = s->looks;
		sweep.zoom = s->zoom;
		sweep.fine = s->fine;
	}
	if (changed & SET_JOB) {
		if (s->job > JOB_AIR && board.job <= JOB_AIR)
			netscan_forget_levels();
		board.job = s->job;
	}
}

/* Send the commands required by the changed settings. */
static void order_board(unsigned int changed)
{
	const unsigned int tuning = SET_KHZ | SET_MODE | SET_GAIN | SET_PPM |
				    SET_CRYSTAL | SET_OFFSET;

	if (changed & SET_ANTENNA) {
		/* Switching has ended the current operation. */
		restart();
	} else if (sweep.on) {
		if (changed & (SET_SCAN | SET_GAIN))
			sweep_start(radio.gain, radio.ppm);
	} else if (board.job) {
		if (changed & SET_JOB ||
		    (changed & tuning &&
		     (board.job == JOB_AIR || board.job == JOB_FRAMES)))
			job_start(radio.khz, radio.gain);
		else if (board.job > JOB_AIR && board.job != JOB_FRAMES &&
			 netscan_due(seconds_now()))
			job_next();
	} else if (changed & (tuning | SET_SCAN | SET_JOB)) {
		tune();
	}
}

/* Copy the current state to @web. */
static void publish(void)
{
	int i;

	for (i = 0; i < KEEPS; i++)
		web.keep[i] = keep_status(i);
	web.set = current_settings();
	web.board = board.fd >= 0;
	web.parked = radio.parked;
	web.port = board.port;
	memcpy(web.build, board.build, sizeof(web.build));
	web.match = board.protocol == PROTOCOL;
	memcpy(web.problem, board.problem, sizeof(web.problem));
	web.antennas = board_has_antennas();
	web.antenna_set = board.antenna_set;
	web.db = demod_level();
	web.lost = radio.missing;
	web.unsent = radio.unsent;
	web.skipped = radio.skipped;
	web.busy = board.busy;
	web.behind = board_behind();
	web.hop = sweep.mhz;
	web.zoomed = sweep.center / (1 - radio.ppm / 1e6);
	web.silent = board.silent;
	web.quiet = demod_level() < demod.squelch;
	web.pieces = board.pieces;
	web.tcp = rtl_connected;
	web.sound_problem = radio.wav ? "it goes to a file" : audio.problem;
	if (board_tuned())
		web.center = true_center();
	if (board.job == JOB_AIR) {
		web.cpu = adsb_status.load;
		web.gaps = adsb_status.gaps;
		web.lost = adsb_status.lost;
	}
	if (sweep.on) {
		web.sweeps = sweep.count;
		memcpy(web.wide, sweep.level, sizeof(web.wide));
	}
}

/* Start and stop recordings, as requested by the page. */
static void apply_record(void)
{
	char mode[8], dir[FOLDER_MAX];
	int i, k;

	snprintf(mode, sizeof(mode), "%s", mode_names[demod.mode]);
	for (k = 0; mode[k]; k++)
		mode[k] = tolower((unsigned char)mode[k]);
	for (i = 0; i < KEEPS; i++) {
		if (!web.record[i])
			continue;
		if (web.record[i] == RECORD_START) {
			folder_get(dir);
			keep_start(i, dir, radio.khz, mode);
		} else {
			keep_stop(i);
		}
		web.record[i] = 0;
		radio.told = -1;
	}
}

/* Connect or disconnect, as requested by the page. */
static void apply_link(void)
{
	const bool same = !*web.want || !strcmp(web.want, board.port.path);

	if (!web.link)
		return;
	board_cancel = false;
	radio.parked = web.link == LINK_OFF;
	memcpy(radio.wanted, web.want, sizeof(radio.wanted));
	if (board.fd >= 0 && (radio.parked || !same)) {
		board_stop();
		board_close();
	}
	if (board.fd < 0) {
		board.port.path[0] = 0;
		board.problem[0] = 0;
	}
	radio.searched = -1;
	web.link = LINK_NONE;
	/* Before the search, which takes a while. */
	publish();
}

static void serve_page(double now)
{
	unsigned int changed;

	pthread_mutex_lock(&web_lock);
	apply_link();
	apply_record();
	changed = web.changed;
	web.changed = 0;
	apply_sound(&web.set, changed);
	apply_tuning(&web.set, changed);
	order_board(changed);
	/* Update interval: 20 ms during a sweep, otherwise 50 ms. */
	if (changed || now - radio.told > (sweep.on ? .02 : .05)) {
		radio.told = now;
		publish();
	}
	pthread_mutex_unlock(&web_lock);
}

/* The web page also runs without a board, the search is repeated every 1 s. */
static void look_for_board(void)
{
	double before;

	if (board_find(*radio.wanted ? radio.wanted : NULL, corrected_dial(),
		       radio.gain)) {
		radio.expect = 0;
		radio.silent = 0;
		before = radio.ppm;
		if (!radio.ppm_given)
			radio.ppm = crystal_load(web_program_dir(),
						 board.port.id);
		if (sweep.on || board.job || radio.ppm != before)
			restart();
	}
	radio.searched = seconds_now() - radio.start;
}

static void open_browser(void)
{
#ifdef __APPLE__
	char cmd[80];

	snprintf(cmd, sizeof(cmd), "open http://localhost:%d", opt.web_port);
	if (system(cmd))
		fputs("cannot open the browser, open the URL manually\n", stderr);
#endif
#ifdef _WIN32
	char url[40];

	snprintf(url, sizeof(url), "http://localhost:%d", opt.web_port);
	ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
#endif
}

static bool page_start(void)
{
	web.set = current_settings();
	web.center = radio.khz;
	if (!web_start(opt.web_port, opt.everyone)) {
		fprintf(stderr,
			"Is the program already running? Then open http://localhost:%d, or end it with\n"
			"Ctrl+C in its terminal. To start a second one: -P %d -T %d\n",
			opt.web_port, opt.web_port + 1, opt.rtl_port + 1);
		return false;
	}
	rtl_start(opt.rtl_port, opt.everyone);
	fprintf(stderr, "http://localhost:%d\n", opt.web_port);
	open_browser();
	return true;
}

/*
 * Keyboard
 */

#ifdef _WIN32

/* The keyboard is available in a console, not in the MSYS2 terminal. */
static void keys_start(void)
{
	const HANDLE out = GetStdHandle(STD_ERROR_HANDLE);
	DWORD mode;

	have_keys = _isatty(0) && GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE),
						 &mode);
	/* Escape sequences, for the status line. */
	if (GetConsoleMode(out, &mode))
		SetConsoleMode(out, mode | 4 /* virtual terminal */);
}

/* Read a key, arrows as in a terminal. Return: number of bytes. */
static int get_key(char *k)
{
	static const char codes[] = "HPMK";
	const char *arrow;
	int c;

	if (!_kbhit())
		return 0;
	c = _getch();
	if (c && c != 0xe0) {
		k[0] = c;
		return 1;
	}
	c = _getch();
	arrow = c ? strchr(codes, c) : NULL;
	if (!arrow)
		return 0;
	k[0] = '\033';
	k[1] = '[';
	k[2] = "ABCD"[arrow - codes];
	return 3;
}

static void keys_stop(void)
{
}

#else

/* Set the terminal to unbuffered, non-blocking input without echo. */
static void keys_start(void)
{
	struct termios t;

	if (!isatty(0) || tcgetattr(0, &terminal_before))
		return;
	t = terminal_before;
	t.c_lflag &= ~(ICANON | ECHO);
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	have_keys = !tcsetattr(0, TCSANOW, &t);
}

static int get_key(char *k)
{
	return read(0, k, 8);
}

static void keys_stop(void)
{
	tcsetattr(0, TCSANOW, &terminal_before);
}

#endif /* _WIN32 */

/* @arrow: final byte of the escape sequence, A to D: up, down, right, left. */
static void arrow_key(char arrow)
{
	double khz = radio.khz;

	switch (arrow) {
	case 'A':
		if (radio.step < (int)ARRAY_SIZE(steps_khz) - 1)
			radio.step++;
		break;
	case 'B':
		if (radio.step > 0)
			radio.step--;
		break;
	case 'C':
		khz += steps_khz[radio.step];
		break;
	case 'D':
		khz -= steps_khz[radio.step];
		break;
	}
	if (in_range(khz))
		radio.khz = khz;
}

static void letter_key(char key)
{
	static const char mode_keys[MODES + 1] = "afnulc";
	const char *mode = key ? strchr(mode_keys, key) : NULL;

	if (mode) {
		demod_set_mode(mode - mode_keys);
		return;
	}
	switch (key) {
	case 'q':
		quit = true;
		break;
	case '+':
	case '=':
		audio.volume = fminf(2, audio.volume * 1.25f);
		break;
	case '-':
		audio.volume *= .8f;
		break;
	case 'm':
		audio.muted = !audio.muted;
		break;
	case ']':
		if (radio.gain < GAIN_MAX)
			radio.gain++;
		break;
	case '[':
		if (radio.gain > 0)
			radio.gain--;
		break;
	case 's':
		demod_set_squelch(demod.squelch <= SQUELCH_OFF);
		break;
	}
}

static void read_keys(void)
{
	char k[8];
	int n;

	if (!have_keys)
		return;
	n = get_key(k);
	if (n <= 0)
		return;
	if (n >= 3 && k[0] == '\033')
		arrow_key(k[2]);
	else
		letter_key(k[0]);
	restart();
}

/*
 * Samples
 */

/* Handle a read timeout. Return: false if the program should end. */
static bool board_silent(void)
{
	if (board.fd < 0 || ++radio.silent <= SILENT_MAX)
		return true;
	fputs(DISCONNECTED, stderr);
	if (!opt.web) {
		radio.gone = true;
		return false;
	}
	board_close();
	return true;
}

/*
 * If the program is too slow, or was held up, continue with the present instead
 * of showing the past. Recordings have to be complete, though.
 */
#define BEHIND_MAX .5 /* s */

static bool skip_old(void)
{
	if (!opt.web || opt.record || (radio.wav && radio.wav != stdout) ||
	    keep_status(KEEP_SOUND).on || keep_status(KEEP_IQ).on ||
	    board.settling || board_behind() < BEHIND_MAX)
		return false;
	board_skip();
	return true;
}

static void count_lost(const struct frame *f)
{
	static bool skipped;
	const uint32_t jump = f->count - radio.expect;

	/* Otherwise, a jump of 1 s or more is a restart of the board. */
	if (board.settling)
		board.settling--;
	else if (radio.expect && jump < (skipped ? 20 * FS : FS)) {
		radio.missing += jump;
		if (skipped)
			radio.skipped += jump;
		radio.unsent += (uint8_t)(f->lost - radio.unsent_count) * FRAME;
	}
	radio.unsent_count = f->lost;
	radio.expect = f->count + FRAME;
	skipped = skip_old();
}

/* Determine the SNR of the packets logged since index @from. */
static void measure_packets(unsigned int from, double center)
{
	struct packet_entry *p;
	double half;

	for (; from != packet_log.n; from++) {
		p = &packet_log.list[from % PACKETS];
		half = fmax(6, (p->dev + p->baud / 2.) / 1e3);
		p->snr = spectrum_snr(p->khz - center, half);
	}
}

/* Pass samples to the spectrum, the rtl_tcp server and the decoders. */
static void feed_page(const struct frame *f)
{
	const double center = true_center();
	unsigned int packets;

	spectrum_feed(f->iq, FRAME);
	demod_follow_noise(spectrum_noise());
	rtl_feed(f->iq, FRAME, radio.khz - center, board.silent);

	pthread_mutex_lock(&web_lock);
	web.cpu = f->load;
	web.gaps = f->gaps;
	web.gain_used = f->gain & 127;
	packets = packet_log.n;
	if (!board.silent && !board.settling)
		decoders_feed(f->iq, FRAME, center, radio.khz);
	measure_packets(packets, center);
	pthread_mutex_unlock(&web_lock);
}

/* Volume for a pipe, where another program plays the sound. */
static float pipe_volume(float a)
{
	return audio.muted || rtl_connected ? 0 : a * audio.volume;
}

static void make_sound(const struct frame *f)
{
	int16_t sound[2 * FRAME], s;
	int i, n = 0;
	float a;

	for (i = 0; i < FRAME; i++) {
		if (!demod_sample(f->iq[i][0] + I * f->iq[i][1], &a))
			continue;
		/* Decoded DMR voice, if any, replaces the demodulated audio. */
		voice_sample(&a);
		s = audio_to_int(a);
		keep_sound(s);
		if (n < (int)ARRAY_SIZE(sound))
			sound[n++] = s;
		if (radio.wav) {
			if (radio.wav == stdout)
				a = pipe_volume(a);
			s = audio_to_int(a);
			if (fwrite(&s, sizeof(s), 1, radio.wav) == 1)
				radio.written++;
		} else if (radio.sound) {
			audio_play(a);
		}
	}
	web_sound(sound, n);
	if (radio.sound && !audio.problem)
		audio_follow_clock();
}

/*
 * Check for a full disk or a closed pipe. Return: false if the program should
 * end. With the web page, it continues without sound.
 */
static bool check_wav(void)
{
	if (!radio.wav || !ferror(radio.wav))
		return true;
	fprintf(stderr, "\naudio stopped, cannot write to %s\n",
		radio.wav == stdout ? "stdout" : opt.wav);
	radio.failed = true;
	if (!opt.web)
		return false;
	if (radio.wav != stdout)
		fclose(radio.wav);
	radio.wav = NULL;
	return true;
}

/* Width of the terminal, characters. */
static int terminal_width(void)
{
#ifdef _WIN32
	CONSOLE_SCREEN_BUFFER_INFO i;

	if (GetConsoleScreenBufferInfo(GetStdHandle(STD_ERROR_HANDLE), &i))
		return i.srWindow.Right - i.srWindow.Left + 1;
#else
	struct winsize w;

	if (!ioctl(2, TIOCGWINSZ, &w) && w.ws_col)
		return w.ws_col;
#endif
	return 80;
}

/*
 * Status line in the terminal, updated in place. It must fit into one line, as
 * each update would begin a new one otherwise.
 */
static void show_status(const struct frame *f)
{
	const float db = demod_level();
	const char *note = "";
	const int width = terminal_width();
	char bar[31], line[300];
	struct text t = { .buf = line, .size = sizeof(line) };
	int i;

	for (i = 0; i < 30; i++)
		bar[i] = i < db / 3 ? '#' : '.';
	bar[30] = 0;
	if (audio.muted)
		note = " MUTE";
	else if (demod.squelch > SQUELCH_OFF)
		note = " SQL";

	text_add(&t, "%.5f MHz %-3s ", radio.khz / 1e3, mode_names[demod.mode]);
	if (width >= 130)
		text_add(&t, "%s ", bar);
	text_add(&t, "%5.1f dB  ", db);
	if (width >= 100)
		text_add(&t, "step %g kHz  gain %d  ", steps_khz[radio.step],
			 f->gain & 127);
	text_add(&t, "vol %.0f%%%s  cpu %d%% gaps %d lost %u",
		 audio.volume * 100, note, f->load, f->gaps, radio.missing);
	if (width >= 80)
		text_add(&t, "  computer %.0f%%, %.1f s behind",
			 board.busy * 100, board_behind());
	fprintf(stderr, "\r%.*s\033[K", width > 1 ? width - 1 : 1, line);
}

/* Print statistics when the time given with -t has elapsed. */
static void show_summary(const struct frame *f, double now)
{
	fprintf(stderr, "\n%.1f s: board cpu %d%% (max %d%%), gaps %d, ", now,
		f->load, radio.load_max, f->gaps);
	fprintf(stderr, "lost samples %u, audio underruns %u, level %.1f dB\n",
		radio.missing, audio.holes, demod_level());
}

/* Return: false if the program should end. */
static bool take_samples(void)
{
	const struct frame *f = board_read(board.fd < 0 ? 50 : 200);
	const double now = seconds_now() - radio.start;

	if (opt.seconds && now >= opt.seconds)
		return false;
	if (board.other) {
		radio.silent = 0;
		return true;
	}
	if (!f)
		return board_silent();

	radio.silent = 0;
	count_lost(f);
	if (opt.web)
		feed_page(f);
	if (!board.silent && !board.settling) {
		record_samples(f->iq, true_center(), radio.khz);
		keep_iq(f->iq, FRAME, true_center(), radio.khz);
	}
	make_sound(f);
	keep_check();
	if (!check_wav())
		return false;
	if (f->load > radio.load_max)
		radio.load_max = f->load;

	/* With the page, nobody reads it all the time. */
	if (now - radio.shown > (opt.web ? 1 : .1) && isatty(2)) {
		radio.shown = now;
		show_status(f);
	}
	if (opt.seconds && now > opt.seconds - .05) {
		show_summary(f, now);
		return false;
	}
	return true;
}

/*
 * Operating modes
 */

/* Receive ADS-B and print the aircraft to the terminal. */
static int run_adsb(void)
{
	double start, shown = 0;
	int silent = 0;

	board.job = JOB_AIR;
	job_start(radio.khz, radio.gain);
	fputs("receiving ADS-B, stop with Ctrl-C\n", stderr);
	start = seconds_now();
	while (!quit && silent < SILENT_MAX) {
		if (opt.seconds && seconds_now() - start >= opt.seconds)
			break;
		board_read(200);
		silent = board.other ? 0 : silent + 1;
		adsb_print_new();
		if (seconds_now() - shown > 1) {
			shown = seconds_now();
			adsb_print_status();
		}
	}
	fputc('\n', stderr);
	if (silent >= SILENT_MAX) {
		fputs(DISCONNECTED, stderr);
		return 1;
	}
	return 0;
}

static bool wav_start(void)
{
	const bool pipe = !strcmp(opt.wav, "-");

	radio.wav = pipe ? wav_stdout() : fopen(opt.wav, "wb");
	if (!radio.wav) {
		perror(opt.wav);
		return false;
	}
	wav_header(radio.wav, pipe ? WAV_ENDLESS : 0);
	return true;
}

/* Update the length in the header and close the file. */
static void wav_finish(void)
{
	if (!radio.wav || radio.wav == stdout)
		return;
	rewind(radio.wav);
	wav_header(radio.wav, radio.written);
	if (ferror(radio.wav) | fclose(radio.wav)) {
		radio.failed = true;
		fprintf(stderr, "%s: write error\n", opt.wav);
		return;
	}
	fprintf(stderr, "wrote %s, %.1f s\n", opt.wav,
		(double)radio.written / AUDIO);
}

/* Return: false if there is no audio output, but it is required. */
static bool sound_start(void)
{
	radio.sound = audio_start(opt.web);
	if (!radio.sound && !audio.problem)
		audio.problem = "no sound device is active";
	if (!audio.problem)
		return true;
	if (!opt.web) {
		fputs("audio output not available, use -w\n", stderr);
		return false;
	}
	fprintf(stderr, "no sound: %s. Continuing without\n", audio.problem);
	return true;
}

static int run_radio(void)
{
	double now;

	if (!opt.wav && !sound_start())
		return 1;
	if (opt.web && !page_start())
		return 1;
	/* Last, because this overwrites existing files. */
	if (opt.record && !record_start(opt.record))
		return 1;
	if (opt.wav && !wav_start())
		return 1;
	keys_start();
	radio.start = seconds_now();

	while (!quit) {
		if (opt.web) {
			now = seconds_now() - radio.start;
			serve_page(now);
			if (board.fd < 0 && !radio.parked &&
			    (radio.searched < 0 || now - radio.searched > 1)) {
				look_for_board();
				continue;
			}
		}
		read_keys();
		if (!take_samples())
			break;
	}
	wav_finish();
	record_finish();
	keep_stop(KEEP_SOUND);
	keep_stop(KEEP_IQ);
	fputc('\n', stderr);
	return radio.gone || radio.failed;
}

static int run_tests(void)
{
	int bad = demod_test();

	bad += adsb_test();
	bad += decoders_test();
	puts(bad ? "FAILED" : "all passed");
	return bad != 0;
}

/*
 * Startup and exit
 */

static void on_signal(int number)
{
	quit = true;
}

#ifdef _WIN32
/*
 * The window is closed, or the user logs off. Windows ends the program when this
 * function returns, or after 5 s. Until then, the main loop can complete files
 * and stop the board. It ends the program before the time is over.
 */
static BOOL WINAPI on_close(DWORD event)
{
	if (event == CTRL_C_EVENT)
		return FALSE;
	quit = true;
	Sleep(4500);
	return TRUE;
}
#endif

static void clean_up(void)
{
	if (have_keys)
		keys_stop();
	if (board.fd < 0)
		return;
	board_stop();
	board_close();
}

static int print_usage(void)
{
	fputs("usage: ./run [options] web [MHZ] [MODE]   user interface in the browser\n"
	      "       ./run [options] MHZ [MODE]         terminal only\n"
	      "       ./run [options] adsb               ADS-B at 1090 MHz, experimental\n"
	      "       ./run diagnose                     check the board, writes a report to send\n"
	      "       ./run flash [FILE]                 write the firmware to the board\n"
	      "       ./run registers                    search the oscillator for more ranges, hours\n"
	      "       ./run --test                       self-tests, no board required\n"
	      "MODE: am, fm, nfm, usb, lsb, cw\n"
	      "MHZ:  363-492, 1800-2934 and 4879-5367 verified;\n"
	      "      713-972, 1071-1461, 2934-4879 and 5367-7321 unverified\n"
	      "  -g N      gain index 0-79, or auto (default)\n"
	      "  -p PPM    crystal correction\n"
	      "  -o KHZ    LO offset from the tuned frequency, -45 to 45 (default 25)\n"
	      "  -D        disable the DC notch\n"
	      "  -a NAME   antenna of the XIAO ESP32-C6: onboard (default), ufl or off\n"
	      "  -w FILE   write audio to a WAV file, - for stdout, without audio output\n"
	      "  -r FILE   record raw I/Q samples, 25 MB per minute\n"
	      "  -R FILE   decode such a recording, no board required\n"
	      "            with -w FILE: write the DMR voice in it\n"
	      "  -t SEC    stop after this time\n"
	      "  -v PCT    volume (default 70)\n"
	      "  -d PORT   USB port (default: detected)\n"
	      "  -P N      port of the web page (default 8073)\n"
	      "  -T N      port of the rtl_tcp server (default 1234)\n"
	      "  -A        accept connections from the network, no password\n"
	      "keys: left/right tune, up/down step, a f n u l c mode, + - volume,\n"
	      "      m mute, [ ] gain, s squelch, q quit\n",
	      stderr);
	return 2;
}

/* Parse the number of an option. Exits if it is invalid. */
static double number(const char *name, const char *value, double lo, double hi,
		     bool whole)
{
	double v;

	if (read_number(value, lo, hi, &v) && (!whole || v == floor(v)))
		return v;
	fprintf(stderr, "%s %s: expected a %snumber from %g to %g\n", name,
		value, whole ? "whole " : "", lo, hi);
	exit(2);
}

/* Also for a board that does not report a switch. */
static bool take_antenna(const char *name)
{
	static const char *const names[ANTENNAS] = { "onboard", "ufl", "off" };
	int i;

	for (i = 0; i < ANTENNAS; i++) {
		if (strcmp(name, names[i]))
			continue;
		board.antenna = i;
		board.antenna_set = true;
		board.antenna_force = true;
		return true;
	}
	fprintf(stderr, "-a %s: expected onboard, ufl or off\n", name);
	exit(2);
}

/* Parse an option with a value. Return: false if the option is unknown. */
static bool take_value(char option, const char *value)
{
	const char name[] = { '-', option, 0 };

	switch (option) {
	case 'g':
		radio.gain = -1;
		if (strcmp(value, "auto"))
			radio.gain = number(name, value, 0, GAIN_MAX, true);
		return true;
	case 'p':
		radio.ppm = number(name, value, -200, 200, false);
		radio.ppm_given = true;
		return true;
	case 'o':
		board.offset = number(name, value, -45, 45, false);
		return true;
	case 'a':
		return take_antenna(value);
	case 'w':
		opt.wav = value;
		return true;
	case 'r':
		opt.record = value;
		return true;
	case 'R':
		opt.play = value;
		return true;
	case 't':
		opt.seconds = number(name, value, 0, 1e9, false);
		return true;
	case 'v':
		audio.volume = number(name, value, 0, 200, false) / 100;
		return true;
	case 'd':
		board.search = value;
		return true;
	case 'P':
		opt.web_port = number(name, value, 1, 65535, true);
		return true;
	case 'T':
		opt.rtl_port = number(name, value, 1, 65535, true);
		return true;
	default:
		return false;
	}
}

/* Parse a positional argument. Return: false if it is invalid. */
static bool take_word(const char *word)
{
	if (opt.flash) {
		opt.firmware = word;
	} else if (!strcmp(word, "flash")) {
		opt.flash = true;
	} else if (!strcmp(word, "web")) {
		opt.web = true;
	} else if (!strcmp(word, "diagnose")) {
		opt.diagnose = true;
		opt.mhz = CRYSTAL_MHZ;
	} else if (!strcmp(word, "registers")) {
		opt.registers = true;
		opt.mhz = CRYSTAL_MHZ;
	} else if (!strcmp(word, "adsb")) {
		opt.adsb = true;
		opt.mhz = ADSB_KHZ / 1e3;
	} else if (*word >= '0' && *word <= '9') {
		opt.mhz = number("frequency in MHz", word, 0, DIAL_MAX / 1e3,
				 false);
	} else {
		opt.mode = mode_by_name(word);
		return opt.mode < MODES;
	}
	return true;
}

static bool take_arguments(int argc, char **argv)
{
	const char *a;
	int i;

	for (i = 1; i < argc; i++) {
		a = argv[i];
		if (!strcmp(a, "-A")) {
			opt.everyone = true;
		} else if (!strcmp(a, "-D")) {
			board.dc_off = false;
		} else if (a[0] == '-' && a[1] && !a[2]) {
			if (++i >= argc || !take_value(a[1], argv[i]))
				return false;
		} else if (!take_word(a)) {
			return false;
		}
	}
	return true;
}

/* Set defaults. Return: false if the frequency is not in any range. */
static bool check_options(void)
{
	if (opt.web && !opt.mhz) {
		opt.mhz = CRYSTAL_MHZ;
		if (opt.mode < 0)
			opt.mode = CW;
	}
	if (opt.mode < 0)
		opt.mode = AM;
	radio.khz = opt.mhz * 1e3;
	return in_range(radio.khz);
}

int main(int argc, char **argv)
{
	int i;

	demod_init();
	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--test"))
			return run_tests();
	}
	if (!take_arguments(argc, argv))
		return print_usage();
	if (opt.play)
		return record_play(opt.play, opt.wav);
	if (opt.flash) {
		signal(SIGINT, on_signal);
		return flash(opt.firmware, web_program_dir());
	}
	if (!check_options())
		return print_usage();

	demod_set_mode(opt.mode);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
#ifdef _WIN32
	SetConsoleCtrlHandler(on_close, TRUE);
#else
	/* Report a closed pipe or connection instead of ending silently. */
	signal(SIGPIPE, SIG_IGN);
#endif
	atexit(clean_up);
	if (opt.diagnose)
		return diagnose(VERSION);
	if (opt.registers)
		return regsearch(VERSION);
	if (!opt.web && !board_find(NULL, corrected_dial(), radio.gain)) {
		fputs("no board found, check the USB connection and the firmware, see docs/firmware-install.md\n",
		      stderr);
		return 1;
	}
	if (opt.adsb && !opt.web)
		return run_adsb();
	return run_radio();
}
