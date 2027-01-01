// SPDX-License-Identifier: GPL-3.0-only
/*
 * Software-defined radio firmware for the ESP32-C6. Streams a bandwidth of
 * 100 kHz over USB, sweeps the spectrum, extracts Mode S transmissions and
 * reports 802.11 and Bluetooth LE packets. Protocol: ../../README.md
 *
 * Commands from the host, one per line. <pll> is the PLL frequency in kHz,
 * <divider> the LO divider bit, 0 or 1, see tuning.h:
 *
 *	T <pll> <divider> [gain]
 *		tune and stream. Gain -1: automatic, see auto_gain()
 *	A <pll> <divider> [gain]
 *		tune and transfer possible Mode S transmissions only, see
 *		pulses.h. Gain -1: AGC of the PHY
 *	Z <pll> <pll> <divider> <gain> <captures> <fine>
 *		levels of a narrow segment, see zoom()
 *	S <gain> <captures> <from>-<to> ...
 *		sweep in sections of 20 MHz. Limits in MHz, each part within one
 *		range
 *	W <ms> <ms BLE> <MHz>,<pll>,<divider> ...
 *		receive beacons on these channels, then Bluetooth LE
 *	L <MHz>,<pll>,<divider>
 *		transfer all 802.11 frames of one channel
 *	V	report the version, see struct version
 *	M	report free memory
 *	XW_HEALTH?
 *		report the state of the board, see health.c
 *	X	stop. Any received byte stops the operation in progress, the
 *		line itself is ignored
 *
 * Commands for experiments are listed at debug().
 */
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_compiler.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "antenna.h"
#include "health.h"
#include "lines.h"
#include "nets.h"
#include "protocol.h"
#include "pulses.h"
#include "radio.h"
#include "soc/usb_serial_jtag_struct.h"
#include "tuning.h"
#include "zoom.h"
#include <assert.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * USB. No driver is used, because interrupts are disabled during capture. The
 * capture loop calls usb_pump() periodically instead.
 */
#define TXQ 16384 /* bytes, a power of two */
#define USB_PACKET 64

union txq {
	uint8_t b[TXQ];
	uint32_t w[TXQ / 4];
};

/*
 * Large buffers are allocated from the heap. It extends above the sample banks,
 * the space for static data below them is limited.
 */
static union txq *txq;
static uint32_t tx_in; /* total bytes queued, tx_out: total bytes sent */
static uint32_t tx_out;

/* Send at most one packet. Does not block. */
static void IRAM_ATTR usb_pump(void)
{
	uint32_t n = tx_in - tx_out;

	if (!n || !USB_SERIAL_JTAG.ep1_conf.serial_in_ep_data_free)
		return;
	if (n > USB_PACKET)
		n = USB_PACKET;
	while (n--)
		USB_SERIAL_JTAG.ep1.val = txq->b[tx_out++ % TXQ];
	USB_SERIAL_JTAG.ep1_conf.val = 1;
}

static __always_inline bool usb_waiting(void)
{
	return USB_SERIAL_JTAG.ep1_conf.serial_out_ep_data_avail;
}

/**
 * usb_queue() - queue a struct, word by word
 * @data: data to send
 * @size: size in bytes, a multiple of 4
 *
 * Context: streaming only, where all queued data consists of whole words.
 *
 * Return: false if the queue has insufficient space, nothing is queued then.
 */
static __always_inline bool usb_queue(const void *data, size_t size)
{
	const uint32_t *p = data;
	uint32_t at = tx_in / 4;

	if (TXQ - (tx_in - tx_out) < size)
		return false;
	for (size_t n = 0; n < size / 4; n++)
		txq->w[at++ % (TXQ / 4)] = p[n];
	tx_in += size;
	return true;
}

/**
 * say() - send bytes and wait for completion
 * @data: data to send
 * @n: number of bytes
 *
 * Context: not during capture. With @n 0, only waits for the queue.
 *
 * Return: false if the host has not read any data for 1 s.
 */
static bool say(const void *data, int n)
{
	const bool full = n && n % USB_PACKET == 0;
	const uint8_t *b = data;
	bool ok;

	for (int idle = 0; (n > 0 || tx_in != tx_out) && idle < 100000;
	     idle++) {
		const uint32_t out = tx_out;

		while (n > 0 && tx_in - tx_out < TXQ) {
			txq->b[tx_in++ % TXQ] = *b++;
			n--;
		}
		usb_pump();
		if (tx_out != out)
			idle = 0;
		else
			esp_rom_delay_us(10);
	}
	ok = tx_in == tx_out;
	tx_out = tx_in;
	if (!ok)
		health_failed++;
	/* After a full packet, the host waits for more. An empty one ends it. */
	for (int i = 0; full && ok && i < 1000; i++) {
		if (USB_SERIAL_JTAG.ep1_conf.serial_in_ep_data_free) {
			USB_SERIAL_JTAG.ep1_conf.val = 1;
			break;
		}
		esp_rom_delay_us(10);
	}
	return ok;
}

/* Send formatted text, at most 79 characters. */
static void reply(const char *format, ...)
{
	char o[80];
	va_list args;

	va_start(args, format);
	vsnprintf(o, sizeof(o), format, args);
	va_end(args);
	say(o, strlen(o));
}

/*
 * Decimation from 16 MS/s to 1 MS/s, 500 kS/s and 100 kS/s. The budget is 10
 * CPU cycles per input sample.
 */
#define TAPS 30
#define SLICE 50 /* samples at 500 kS/s per filter run */

static struct frame frame = { .magic = FRAME_MAGIC };
static int fill; /* samples in the frame */
static uint32_t count;

static int32_t taps[TAPS / 2]; /* first half, the filter is symmetric */
static int16_t re[TAPS + SLICE];
static int16_t im[TAPS + SLICE];
static int have; /* new samples in re and im */
static int32_t old_re;
static int32_t old_im;

/* FIR low-pass with a cutoff of 47 kHz and a Hamming window. */
static void filter_init(void)
{
	const float pi = (float)M_PI;
	float h[TAPS];
	float sum = 0;

	for (int i = 0; i < TAPS; i++) {
		const float t = i - (TAPS - 1) / 2.f;
		const float w = .54f + .46f * cosf(2 * pi * t / TAPS);

		h[i] = w * sinf(2 * pi * .094f * t) / t;
		sum += h[i];
	}
	for (int i = 0; i < TAPS / 2; i++)
		taps[i] = lrintf(h[i] / sum * 65536);
}

static __always_inline int32_t fir(const int16_t *x)
{
	int32_t s = 1 << 14;

#pragma GCC unroll 15
	for (int i = 0; i < TAPS / 2; i++)
		s += taps[i] * (x[i] + x[TAPS - 1 - i]);
	return s >> 15;
}

/* Append one output sample to the frame, queue the frame when it is full. */
static void IRAM_ATTR put(int32_t i, int32_t q)
{
	frame.word[fill] = (i & 0xffff) | (uint32_t)q << 16;
	count++;
	if (++fill < FRAME)
		return;
	fill = 0;
	frame.count = count;
	health_sent++;
	if (!usb_queue(&frame, sizeof(frame)))
		frame.lost++;
}

/**
 * add8() - mix 8 samples by fs/4 and accumulate them
 * @x: samples in the format of the capture unit
 * @r: accumulator for I
 * @i: accumulator for Q
 *
 * Shifts the wanted signal from -4 MHz to 0, and the DC offset of the receiver
 * to 4 MHz.
 *
 * I and Q are added in one word. This is valid while the sums fit into the
 * 10 bits of a field, i.e. for levels of up to 1/8 of full scale. A borrow from
 * I changes Q by 1 LSB, which is below the noise. The gain field cancels.
 */
static __always_inline void add8(const uint32_t *x, int32_t *r, int32_t *i)
{
	const uint32_t a = x[0] - x[2] + x[4] - x[6];
	const uint32_t b = x[1] - x[3] + x[5] - x[7];

	*r += (int32_t)(((a << 10) - b) << 12) >> 22;
	/* Conjugate, as the receiver inverts the spectrum. */
	*i -= (int32_t)((a + (b << 10)) << 12) >> 22;
}

/* Decimate 32 samples to one at 500 kS/s. */
static __always_inline void add32(const uint32_t *x)
{
	int32_t r1 = 0, i1 = 0;
	int32_t r2 = 0, i2 = 0;

	add8(x, &r1, &i1);
	add8(x + 8, &r1, &i1);
	add8(x + 16, &r2, &i2);
	add8(x + 24, &r2, &i2);
	/* The 1-2-1 kernel has a double zero at 500 kHz, which aliases to 0. */
	re[TAPS + have] = old_re + 2 * r1 + r2;
	im[TAPS + have] = old_im + 2 * i1 + i2;
	old_re = r2;
	old_im = i2;
	have++;
}

static void IRAM_ATTR slice_done(void)
{
	for (int k = 5; k <= SLICE; k += 5)
		put(fir(re + k), fir(im + k));
	memcpy(re, re + SLICE, TAPS * sizeof(*re));
	memcpy(im, im + SLICE, TAPS * sizeof(*im));
	have = 0;
}

/* Remaining samples of an incomplete block of 32. */
static uint32_t rest[32];
static int nrest;

/**
 * next32() - get the next 32 samples of a bank as a contiguous block
 * @ring: bank
 * @from: read position, advanced
 * @n: remaining samples, decremented
 *
 * Samples are normally used in place. They are copied only across the end of
 * the bank and across a bank switch.
 *
 * Return: the samples, or NULL if the block is not complete yet.
 */
static __always_inline const uint32_t *next32(const uint32_t *ring,
					      uint32_t *from, uint32_t *n)
{
	const uint32_t *x = ring + *from;

	if (likely(!nrest && *n >= 32 && *from <= RING - 32)) {
		*from = (*from + 32) & (RING - 1);
		*n -= 32;
		return x;
	}
	rest[nrest++] = *x;
	*from = (*from + 1) & (RING - 1);
	(*n)--;
	if (nrest < 32)
		return NULL;
	nrest = 0;
	return rest;
}

/*
 * Decimate samples into frames. Must not be inlined: the caller may reside in
 * flash, but this function has to execute from RAM to meet the cycle budget.
 */
static void NOINLINE_ATTR IRAM_ATTR process(const uint32_t *ring, uint32_t from,
					    uint32_t n)
{
	while (n) {
		const uint32_t *x = next32(ring, &from, &n);

		if (!x)
			continue;
		add32(x);
		if (have == SLICE) {
			slice_done();
			usb_pump();
		} else if (have == SLICE / 2) {
			usb_pump();
		}
	}
}

/*
 * ADS-B. Only sections with a possible preamble are transferred, the full
 * 2 MS/s exceed the USB throughput.
 */
static struct piece piece = { .magic = PIECE_MAGIC };

static void IRAM_ATTR piece_out(void)
{
	piece.load = frame.load;
	piece.gain = frame.gain;
	piece.gaps = frame.gaps;
	piece.lost = frame.lost;
	if (!usb_queue(&piece, sizeof(piece)))
		frame.lost++;
}

/* Not inlined, see process(). */
static void NOINLINE_ATTR IRAM_ATTR process_pulses(const uint32_t *ring,
						   uint32_t from, uint32_t n)
{
	while (n) {
		const uint32_t *x = next32(ring, &from, &n);

		if (!x)
			continue;
		pulses_add32(x);
		if (npw % 64 == 0)
			usb_pump();
		if (npw == PBLOCK)
			pulses_scan(&piece, piece_out);
	}
}

/*
 * Capture. The two banks are used alternately: one is processed while the other
 * is filled. The hardware does not report the exact position at which it left a
 * bank. The area around the expected position is therefore filled with a marker
 * beforehand, and the first intact marker is the end of the data.
 */
#define SWITCH 12288 /* samples per bank turn */
#define GUARD 1024 /* words filled with the marker */
#define MARK 0xa5a0055a
#define STUCK 1300 /* bank turns without USB progress, approx. 1 s */
/* CPU cycles until a bank turn must have ended: 10 ms, normally 0.77 ms. */
#define STALLED 1600000

static void IRAM_ATTR mark(int bank, uint32_t at)
{
	for (int i = 0; i < GUARD; i++)
		bank_write(bank, at + i, MARK);
}

static void mark_all(int bank)
{
	for (int i = 0; i < RING; i++)
		bank_write(bank, i, MARK);
}

static void stream_reset(void)
{
	tx_in = 0;
	tx_out = 0;
	have = 0;
	nrest = 0;
	fill = 0;
	old_re = 0;
	old_im = 0;
	frame.gaps = 0;
	frame.lost = 0;
	memset(re, 0, sizeof(re));
	memset(im, 0, sizeof(im));
	pulses_reset();
	mark_all(0);
	mark_all(1);
}

/**
 * turn_end() - find the end of the data in a bank
 * @bank: bank that the capture unit has left
 * @from: start position of the data
 * @pos: last capture position read before the switch
 *
 * Counts a gap if no marker is found, or if the switch was late enough for the
 * capture unit to have passed the markers.
 *
 * Return: position after the last sample.
 */
static __always_inline uint32_t turn_end(int bank, uint32_t from, uint32_t pos)
{
	const uint32_t late = ((pos - from) & (RING - 1)) - SWITCH;
	uint32_t limit = GUARD - 256;
	uint32_t end = pos;

	while (bank_read(bank, end) != MARK && --limit)
		end = (end + 1) & (RING - 1);
	if (!limit || late > GUARD / 2 - 256)
		frame.gaps++;
	return end;
}

static __always_inline void wait_cycles(uint32_t since, uint32_t cycles)
{
	while (esp_cpu_get_cycle_count() - since < cycles)
		;
}

/*
 * Automatic gain control. The AGC of the PHY is designed for the preamble of
 * 802.11 frames and is not used here. This one evaluates a subset of the
 * samples of each bank turn (0.8 ms).
 *
 * Levels above 1/8 of full scale overflow in add8(). The gain is reduced within
 * 3 ms of reaching that range. It is raised slowly, after 10 s without a strong
 * signal, to remain constant during pauses in a transmission.
 */
/* Below 55, ADC noise dominates, above it front-end noise. */
#define AUTO_BEST 60
#define AUTO_LOOKS 128 /* samples evaluated per bank turn */
#define AUTO_MANY 8 /* samples above the limit required for a detection */
#define AUTO_LIMIT 56 /* amplitude, 64 is 1/8 of full scale */
#define AUTO_LASTS 3 /* bank turns, shorter bursts are ignored */
#define AUTO_DOWN 6
#define AUTO_WAIT 13000 /* bank turns, 10 s */
#define AUTO_UP 200 /* bank turns per step up */

static struct {
	bool on;
	int gain;
	int quiet; /* bank turns since the last strong signal */
	int strong; /* consecutive bank turns above the limit */
	int loud; /* consecutive bank turns above 2/3 of the limit */
} agc;

static void IRAM_ATTR auto_gain(const uint32_t *ring, uint32_t from)
{
	int strong = 0, loud = 0;

	for (int i = 0; i < AUTO_LOOKS; i++) {
		/* Not a multiple of 4, the period of the wanted signal. */
		const uint32_t at = from + i * 95;
		const uint32_t v = ring[at & (RING - 1)];
		const uint32_t w = ring[(at + 2) & (RING - 1)];
		/* The difference is twice the wanted signal, without DC. */
		const int di = abs(((int32_t)(v << 22) >> 22) -
				   ((int32_t)(w << 22) >> 22));
		const int dq = abs(((int32_t)(v << 12) >> 22) -
				   ((int32_t)(w << 12) >> 22));
		const int top = di > dq ? di : dq;

		strong += top > 2 * AUTO_LIMIT;
		loud += top > 2 * AUTO_LIMIT * 2 / 3;
	}
	agc.strong = strong > AUTO_MANY ? agc.strong + 1 : 0;
	agc.loud = loud > AUTO_MANY ? agc.loud + 1 : 0;
	agc.quiet++;
	if (agc.loud >= AUTO_LASTS)
		agc.quiet = 0;
	if (agc.strong >= AUTO_LASTS) {
		agc.gain = agc.gain > AUTO_DOWN ? agc.gain - AUTO_DOWN : 0;
		radio_gain(agc.gain);
	} else if (agc.quiet > AUTO_WAIT && agc.gain < AUTO_BEST) {
		agc.quiet -= AUTO_UP;
		radio_gain(++agc.gain);
	}
}

/**
 * stream() - capture and send until a byte arrives or USB stalls for 1 s
 * @pulses: send possible Mode S transmissions only
 *
 * Also ends if the capture unit stops. Interrupts and watchdogs are off, nothing
 * else would end the loop. The host then finds the board silent, and tunes it
 * again, which restarts the capture.
 */
static void IRAM_ATTR stream(bool pulses)
{
	static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
	uint32_t from;
	int bank = 0;
	int stuck = 0;
	bool stalled = false;

	stream_reset();
	portENTER_CRITICAL(&mux);
	radio_start(bank);
	esp_rom_delay_us(20);
	from = (radio_pos() - 64) & (RING - 1);

	while (!usb_waiting() && stuck < STUCK) {
		const uint32_t *ring = bank_samples(bank);
		const uint32_t begin = esp_cpu_get_cycle_count();
		uint32_t pos, start, end, out, n;

		for (;;) {
			pos = radio_pos();
			if (((pos - from) & (RING - 1)) >= SWITCH)
				break;
			if (esp_cpu_get_cycle_count() - begin > STALLED) {
				stalled = true;
				break;
			}
			usb_pump();
		}
		if (stalled)
			break;
		radio_bank(!bank);
		start = esp_cpu_get_cycle_count();
		/* Wait for the last samples to be written. */
		wait_cycles(start, 200);
		end = turn_end(bank, from, pos);

		if (agc.on)
			auto_gain(ring, from);
		out = tx_out;
		n = (end - from) & (RING - 1);
		if (pulses)
			process_pulses(ring, from, n);
		else
			process(ring, from, n);
		stuck = tx_out == out ? stuck + 1 : 0;

		frame.gain = bank_read(bank, from) >> 20;
		/* Expected end of this bank's next turn. */
		mark(bank, end + 2 * SWITCH);
		from = end;
		bank = !bank;
		/* 10 cycles per sample, result in percent. */
		frame.load =
			(esp_cpu_get_cycle_count() - start) / (SWITCH / 10);
	}
	radio_stop();
	portEXIT_CRITICAL(&mux);
	if (stalled)
		printf("the capture unit has stopped\n");
	/*
	 * Drop complete frames, but send the rest of the one in progress. The
	 * host would otherwise take the next reply for it. The queue ends with
	 * a complete frame.
	 */
	tx_in = tx_out + (tx_in - tx_out) %
				 (pulses ? sizeof(piece) : sizeof(frame));
	say(NULL, 0);
	tx_in = 0;
	tx_out = 0;
}

/*
 * Sweep: 80 MS/s and a 1024-point FFT. Of the 80 MHz, 20 MHz are used per
 * section, which corresponds to 256 bins.
 */
#define FFT_SIZE 1024
#define FFT_BITS 10
#define BINS HOP_LEVELS
#define BIN_KHZ(bins) ((bins) * 625 / 8) /* 78.125 kHz per bin */
#define BLOCKS 8 /* FFTs per capture */
#define BLOCK_STEP 2040 /* samples from one FFT to the next */
/*
 * Bins between the LO and the used part, 2.5 MHz. Excludes the DC offset of the
 * receiver.
 */
#define SKIP 32

/**
 * struct part - part of the spectrum to sweep, within one range
 * @from: lower limit, MHz
 * @to: upper limit, MHz
 */
struct part {
	unsigned int from;
	unsigned int to;
};

/*
 * In ranges with a weak LO ratio, the stronger ratios convert cellular and
 * 802.11 signals to the same IF. When the LO is moved, the wanted signal and
 * these spurious responses shift by different amounts. Each section is
 * therefore measured with several LO settings, and the minimum per bin is kept.
 *
 * The values are the bins by which the LO is lowered. The last two place it
 * above the section.
 */
static const int16_t shifts[] = { 0, 16, 48, -320, -336 };

static int32_t *fft_re;
static int32_t *fft_im;
static int32_t *turn_re;
static int32_t *turn_im;
static int16_t *window;
static int16_t *reversed; /* bit-reversed indices */

static void sweep_init(void)
{
	for (int i = 0; i < FFT_SIZE / 2; i++) {
		const double a = 2 * M_PI * i / FFT_SIZE;

		turn_re[i] = lrint(cos(a) * 2147483647.);
		turn_im[i] = lrint(-sin(a) * 2147483647.);
	}
	for (int i = 0; i < FFT_SIZE; i++) {
		const float a = 2 * (float)M_PI * i / FFT_SIZE;

		window[i] = lrintf((.5f - .5f * cosf(a)) * 32767);
		for (int b = 0; b < FFT_BITS; b++)
			reversed[i] |= (i >> b & 1) << (FFT_BITS - 1 - b);
	}
}

static __always_inline int32_t mul(int32_t a, int32_t b)
{
	return (int32_t)((int64_t)a * b >> 32) * 2;
}

/* In-place radix-2 FFT. The input is in bit-reversed order. */
static void IRAM_ATTR fft(void)
{
	int32_t *fr = fft_re;
	int32_t *fi = fft_im;

	for (int half = 1; half < FFT_SIZE; half *= 2) {
		for (int j = 0; j < half; j++) {
			const int32_t c = turn_re[j * (FFT_SIZE / 2 / half)];
			const int32_t s = turn_im[j * (FFT_SIZE / 2 / half)];

			for (int a = j; a < FFT_SIZE; a += 2 * half) {
				const int b = a + half;
				const int32_t r = mul(fr[b], c) - mul(fi[b], s);
				const int32_t i = mul(fr[b], s) + mul(fi[b], c);

				fr[b] = fr[a] - r;
				fi[b] = fi[a] - i;
				fr[a] += r;
				fi[a] += i;
			}
		}
	}
}

/**
 * half_db() - convert power to a level in steps of 0.5 dB
 * @p: power
 *
 * Calculates 20 log10(p) - 40, with an error of approx. half a step. The
 * position of the highest bit is the integer part of log2(p), and the 8 bits
 * below it approximate the fractional part.
 *
 * Return: level, limited to 0 to 255.
 */
static uint8_t half_db(uint64_t p)
{
	uint32_t log2, below;
	int e, v;

	if (!p)
		return 0;
	e = 63 - __builtin_clzll(p);
	below = (e >= 8 ? p >> (e - 8) : p << (8 - e)) & 255;
	log2 = e * 256 + below;
	v = (int)(log2 * 1541 >> 16) - 40; /* 6.02 steps per octave */
	if (v < 0)
		return 0;
	return v > 255 ? 255 : v;
}

/* Fill bank 0 once. Return: position of the oldest sample. */
static uint32_t capture(uint32_t rate)
{
	uint32_t at;

	radio_rate = rate;
	radio_start(0);
	esp_rom_delay_us(rate == RATE_80M ? 220 : 1050);
	at = radio_pos();
	radio_stop();
	radio_rate = RATE_16M;
	esp_rom_delay_us(5);
	return at;
}

/* Load samples of bank 0 into the FFT, windowed, in bit-reversed order. */
static void fft_load(uint32_t at)
{
	for (int i = 0; i < FFT_SIZE; i++) {
		const uint32_t x = bank_read(0, at + i);
		const int32_t re10 = (int32_t)(x << 22) >> 22;
		const int32_t im10 = (int32_t)(x << 12) >> 22;

		fft_re[reversed[i]] = re10 * window[i] >> 11;
		fft_im[reversed[i]] = im10 * window[i] >> 11;
	}
}

/**
 * look() - capture once and measure a section of 20 MHz
 * @top: level per bin, raised to the maximum of the old and the new value
 * @first: bins from the LO to the first level
 * @step: 1 or -1, direction in the FFT
 *
 * Return: gain index in use.
 */
static uint8_t look(uint8_t *top, int first, int step)
{
	static uint64_t sum[BINS];
	const uint32_t at = capture(RATE_80M);

	memset(sum, 0, sizeof(sum));
	for (int b = 0; b < BLOCKS; b++) {
		fft_load(at + 64 + b * BLOCK_STEP);
		fft();
		for (int i = 0; i < BINS; i++) {
			const int k = step * (first + i) & (FFT_SIZE - 1);
			const int64_t r = fft_re[k];
			const int64_t q = fft_im[k];

			sum[i] += r * r + q * q;
		}
	}
	for (int i = 0; i < BINS; i++) {
		const uint8_t v = half_db(sum[i]);

		if (v > top[i])
			top[i] = v;
	}
	return bank_read(0, at) >> 20;
}

static const struct range *range_of(unsigned int mhz)
{
	int n = 0;

	while (n < RANGES - 1 && (int)mhz >= ranges[n].max)
		n++;
	return &ranges[n];
}

/**
 * sweep_hop() - measure one section
 * @f: frame to fill in
 * @mhz: lower edge of the section, MHz
 * @range: range that contains the section
 * @looks: captures per LO setting, the maximum is kept
 *
 * Return: false if a byte has arrived, the frame is incomplete then.
 */
static bool sweep_hop(struct sweep_frame *f, unsigned int mhz,
		      const struct range *range, int looks)
{
	static uint8_t top[BINS];
	const int turns = abs(range->n);
	/* 5/6 and 6/6 are the strongest ratios, one LO setting is enough. */
	const bool normal = range->n == 5 || range->n == 6;
	const int settings = normal ? 1 : (int)ARRAY_SIZE(shifts);

	/* The other ranges are wide: use a third of the captures. */
	if (!normal && range->n != 1)
		looks = (looks + 2) / 3;

	memset(f->level, 255, sizeof(f->level));
	for (int s = 0; s < settings; s++) {
		const uint32_t lo =
			(int)mhz * 1000 - BIN_KHZ(SKIP) - BIN_KHZ(shifts[s]);
		const uint32_t pll = (lo * 6 + turns / 2) / turns;

		if (usb_waiting())
			return false;
		if (pll < PLL_MIN || pll > PLL_MAX)
			continue;
		radio_hop(pll, range->divider);
		memset(top, 0, sizeof(top));
		for (int i = 0; i < looks; i++) {
			if (usb_waiting())
				return false;
			/* Reversed, as the receiver inverts the spectrum. */
			f->gain = look(top, SKIP + shifts[s],
				       range->n > 0 ? -1 : 1);
		}
		for (int i = 0; i < BINS; i++) {
			if (top[i] < f->level[i])
				f->level[i] = top[i];
		}
	}
	f->mhz = mhz;
	return true;
}

/* Sweep a part once. Return: false if the sweep has to stop. */
static bool sweep_part(const struct part *part, int looks)
{
	static struct sweep_frame f = { .magic = SWEEP_MAGIC };
	const struct range *range = range_of(part->from);

	for (unsigned int mhz = part->from; mhz < part->to; mhz += HOP) {
		if (!sweep_hop(&f, mhz, range, looks) || !say(&f, sizeof(f)))
			return false;
	}
	return true;
}

/* Repeat all parts until a byte arrives or the host stops reading. */
static void sweep(const struct part *part, int parts, int gain, int looks)
{
	int p = 0;

	radio_tune(2440000, false, gain);
	radio_wide();
	while (sweep_part(&part[p], looks))
		p = (p + 1) % parts;
}

static struct zoom_frame *zoom_out;
static uint64_t *zoom_sum;

/* Filter and decimate bank 0 into the FFT input. */
static void IRAM_ATTR zoom_load(uint32_t at, bool above)
{
	const uint32_t *ring = bank_samples(0);

	for (int i = 0; i < FFT_SIZE; i++) {
		const uint32_t from = at + ZOOM_SKIP + i * ZOOM_STEP;
		int32_t r = 0, q = 0;

		if (i < ZOOM_N) {
			if (above)
				zoom_sample(ring, RING - 1, from, &r, &q, true);
			else
				zoom_sample(ring, RING - 1, from, &r, &q,
					    false);
			r = zoom_scale(r, i);
			q = zoom_scale(q, i);
		}
		fft_re[reversed[i]] = r;
		fft_im[reversed[i]] = q;
	}
}

/**
 * zoom_side() - measure the segment with one LO setting, keep the minimum
 * @looks: number of captures to average
 * @fine: capture at 16 MS/s instead of 80 MS/s
 * @above: the LO is above the segment
 * @shift: bins from the center of the segment to the tuned frequency
 *
 * Return: false if a byte has arrived.
 */
static bool zoom_side(int looks, bool fine, bool above, int shift)
{
	uint64_t *const sum = zoom_sum;

	memset(sum, 0, ZOOM_BINS * sizeof(*sum));
	for (int l = 0; l < looks; l++) {
		const uint32_t at = capture(fine ? RATE_16M : RATE_80M);

		if (usb_waiting())
			return false;
		zoom_out->gain = bank_read(0, at) >> 20;
		zoom_load(at, above);
		fft();
		for (int i = 0; i < ZOOM_BINS; i++) {
			const int k = (i - ZOOM_BINS / 2 - shift) &
				      (FFT_SIZE - 1);
			const int64_t r = fft_re[k];
			const int64_t q = fft_im[k];

			sum[i] += (r * r + q * q) >> ZOOM_POWER;
		}
	}
	for (int i = 0; i < ZOOM_BINS; i++) {
		const int v = half_db(sum[i] / looks) + zoom_lift[i];

		if (v < zoom_out->level[i])
			zoom_out->level[i] = v;
	}
	return true;
}

/**
 * zoom() - measure a narrow segment repeatedly until a byte arrives
 * @pll: PLL frequencies for the LO below and above the segment, kHz, 0: unused.
 *	For negative LO ratios, above and below
 * @divider: LO divider bit
 * @gain: gain index
 * @looks: captures per LO setting
 * @fine: capture at 16 MS/s instead of 80 MS/s
 *
 * Signals received through another LO ratio appear at different positions in
 * the two measurements and are suppressed by the minimum.
 */
static void zoom(const unsigned int pll[2], bool divider, int gain, int looks,
		 bool fine)
{
	struct zoom_frame *const f = zoom_out;
	const bool both = pll[0] && pll[1];

	f->magic = ZOOM_MAGIC;
	f->pll = pll[0] ? pll[0] : pll[1];
	f->fine = fine;
	radio_tune(f->pll, divider, gain);
	if (!fine)
		radio_wide();
	do {
		memset(f->level, 255, sizeof(f->level));
		for (int above = 0; above < 2; above++) {
			if (!pll[above])
				continue;
			if (both)
				radio_hop(pll[above], divider);
			if (!zoom_side(looks, fine, above,
				       both && above ? ZOOM_SHIFT : 0))
				return;
		}
	} while (say(f, sizeof(*f)) && !usb_waiting());
}

/**
 * struct stop - 802.11 channel to receive
 * @mhz: center frequency, MHz
 * @pll: PLL frequency, kHz
 * @divider: LO divider bit
 */
struct stop {
	unsigned int mhz;
	unsigned int pll;
	int divider;
};

/**
 * listen() - forward received packets for a given time
 * @mhz: channel frequency to report in the packets, 0 for Bluetooth LE
 * @ms: duration, ms
 *
 * Return: false if the operation has to stop.
 */
static bool listen(unsigned int mhz, int ms)
{
	struct packet p;
	TickType_t end;

	nets_turn(mhz);
	end = xTaskGetTickCount() + pdMS_TO_TICKS(ms);
	while ((int)(end - xTaskGetTickCount()) > 0) {
		if (usb_waiting())
			return false;
		if (nets_get(&p, 10) && !say(&p, sizeof(p)))
			return false;
	}
	p = (struct packet){
		.magic = PACKET_MAGIC,
		.mhz = mhz,
		.kind = PACKET_TURN,
		.more = nets_heard,
	};
	return say(&p, sizeof(p));
}

static bool listen_wifi(const struct stop *stop, int stops, int ms)
{
	bool go = true;

	if (stops)
		nets_wifi(true);
	for (int i = 0; go && i < stops; i++) {
		radio_hop(stop[i].pll, stop[i].divider);
		go = listen(stop[i].mhz, ms);
	}
	nets_wifi(false);
	return go;
}

static bool listen_ble(int ms, bool alone)
{
	bool go;

	if (nets_ble(true))
		go = listen(0, ms);
	else
		/* No Bluetooth. Stop if there are no 802.11 channels either. */
		go = listen(0, 100) && !alone;
	nets_ble(false);
	return go;
}

/**
 * networks() - cycle through channels and Bluetooth LE until a byte arrives
 * @stop: 802.11 channels
 * @stops: number of channels, may be 0
 * @ms: time per channel, ms
 * @ble_ms: time for Bluetooth LE, ms, may be 0
 */
static void networks(const struct stop *stop, int stops, int ms, int ble_ms)
{
	radio_wifi();
	while (listen_wifi(stop, stops, ms)) {
		bool go;

		if (!ble_ms)
			continue;
		if (stops)
			radio_wifi();
		go = listen_ble(ble_ms, !stops);
		/* Bluetooth has reconfigured the receiver, restore it. */
		if (stops)
			radio_wifi();
		if (!go)
			break;
	}
}

/* Transfer all 802.11 frames of one channel until a byte arrives. */
static void frames(const struct stop *stop)
{
	radio_wifi();
	radio_hop(stop->pll, stop->divider);
	nets_frames();
	while (listen(stop->mhz, 500))
		;
	nets_wifi(false);
}

/* Send a full bank of samples in the capture format, oldest first. */
static void raw(void)
{
	const uint32_t magic = RAW_MAGIC;
	const uint32_t *w = bank_samples(0);
	uint32_t first;

	mark_all(0);
	radio_start(0);
	esp_rom_delay_us(3000);
	first = (radio_pos() + 32) & (RING - 1);
	radio_stop();
	esp_rom_delay_us(10);
	say(&magic, sizeof(magic));
	say(w + first, (RING - first) * 4);
	say(w, first * 4);
}

/**
 * debug() - run a command for experiments
 * @line: command
 *
 *	R, R80				raw samples at 16 or 80 MS/s
 *	i <block> <host> <reg>		read an analog register
 *	I <block> <host> <reg> <value>	write an analog register
 *	p <address>			read a digital register
 *	P <address> <value>		write a digital register
 *	F <MHz> <offset kHz>		set the PLL only
 *	N <pll> <divider> <gain>	tune without streaming
 *
 * Return: false if the line is none of these commands.
 */
static bool debug(const char *line)
{
	unsigned int a, b, c, d;
	int e;

	if (!strcmp(line, "R")) {
		raw();
	} else if (!strcmp(line, "R80")) {
		radio_rate = RATE_80M;
		raw();
		radio_rate = RATE_16M;
	} else if (sscanf(line, "i %x %u %u", &a, &b, &c) == 3) {
		reply("=%02x\n", rom_chip_i2c_readReg(a, b, c));
	} else if (sscanf(line, "I %x %u %u %x", &a, &b, &c, &d) == 4) {
		rom_chip_i2c_writeReg(a, b, c, d);
		reply("=%02x\n", rom_chip_i2c_readReg(a, b, c));
	} else if (sscanf(line, "p %x", &a) == 1) {
		reply("=%08lx\n", (unsigned long)REG_READ(a));
	} else if (sscanf(line, "P %x %x", &a, &b) == 2) {
		REG_WRITE(a, b);
		reply("=%08lx\n", (unsigned long)REG_READ(a));
	} else if (sscanf(line, "F %u %d", &a, &e) == 2) {
		phy_set_freq(a, e);
		esp_rom_delay_us(300);
		reply("=ok\n");
	} else if (sscanf(line, "N %u %u %d", &a, &b, &e) == 3) {
		radio_tune(a, b, e);
		reply("=gain max %d\n", radio_max_gain());
	} else {
		return false;
	}
	return true;
}

/* Command handlers. Return: false if the line is a different command. */

static bool command_sweep(const char *line)
{
	struct part part[RANGES];
	int gain, looks, at, used;
	int parts = 0;

	if (sscanf(line, "S %d %d%n", &gain, &looks, &at) != 2)
		return false;
	while (parts < RANGES) {
		struct part *p = &part[parts];

		if (sscanf(line + at, " %u-%u%n", &p->from, &p->to, &used) != 2)
			break;
		if (p->from >= p->to || p->to > 7400)
			return true;
		parts++;
		at += used;
	}
	if (parts && looks > 0 && looks <= 50)
		sweep(part, parts, gain, looks);
	return true;
}

static bool command_zoom(const char *line)
{
	unsigned int pll[2], divider, looks, fine;
	int gain;

	if (sscanf(line, "Z %u %u %u %d %u %u", &pll[0], &pll[1], &divider,
		   &gain, &looks, &fine) != 6)
		return false;
	for (int i = 0; i < 2; i++) {
		if (pll[i] < PLL_MIN || pll[i] > PLL_MAX)
			pll[i] = 0;
	}
	if ((pll[0] || pll[1]) && looks > 0 && looks <= 50)
		zoom(pll, divider, gain, looks, fine);
	return true;
}

static bool command_networks(const char *line)
{
	static struct stop stop[48];
	int ms, ble_ms, at, used;
	int stops = 0;

	if (sscanf(line, "W %d %d%n", &ms, &ble_ms, &at) != 2)
		return false;
	while (stops < (int)ARRAY_SIZE(stop)) {
		struct stop *s = &stop[stops];

		if (sscanf(line + at, " %u,%u,%d%n", &s->mhz, &s->pll,
			   &s->divider, &used) != 3)
			break;
		if (s->pll >= PLL_MIN && s->pll <= PLL_MAX)
			stops++;
		at += used;
	}
	if (ms < 10 || ms > 5000 || ble_ms < 0 || ble_ms > 60000)
		return true;
	if (stops || ble_ms)
		networks(stop, stops, ms, ble_ms);
	return true;
}

static bool command_frames(const char *line)
{
	struct stop s;

	if (sscanf(line, "L %u,%u,%d", &s.mhz, &s.pll, &s.divider) != 3)
		return false;
	if (s.pll >= PLL_MIN && s.pll <= PLL_MAX)
		frames(&s);
	return true;
}

static bool command_version(const char *line)
{
	struct version v = {
		.magic = VERSION_MAGIC,
		.protocol = PROTOCOL,
		.features = FEATURE_HEALTH |
			    (antenna_found() ? FEATURE_ANTENNA : 0),
	};

	if (strcmp(line, "V"))
		return false;
	strlcpy(v.build, esp_app_get_description()->version, sizeof(v.build));
	say(&v, sizeof(v));
	return true;
}

/* Works on any board, so that the host can switch if it was not recognized. */
static bool command_antenna(const char *line)
{
	int which;

	if (line[0] != 'B')
		return false;
	if (sscanf(line + 1, " %d", &which) == 1 && which >= 0 &&
	    which < ANTENNAS)
		antenna_select(which);
	return true;
}

static bool command_memory(const char *line)
{
	if (strcmp(line, "M"))
		return false;
	reply("=free %u, minimum %u\n",
	      (unsigned int)esp_get_free_heap_size(),
	      (unsigned int)esp_get_minimum_free_heap_size());
	return true;
}

static bool command_stream(const char *line)
{
	unsigned int khz, divider;
	int gain = -1;

	if (line[0] != 'T' && line[0] != 'A')
		return false;
	if (sscanf(line + 1, " %u %u %d", &khz, &divider, &gain) < 2)
		return true;
	if (khz < PLL_MIN || khz > PLL_MAX || divider > 1)
		return true;
	agc.on = gain < 0 && line[0] == 'T';
	agc.gain = AUTO_BEST;
	agc.quiet = 0;
	agc.strong = 0;
	agc.loud = 0;
	radio_tune(khz, divider, agc.on ? AUTO_BEST : gain);
	printf("PLL at %u kHz, gain %d of %d\n", khz, gain,
	       radio_max_gain());
	/* Valid until the first bank turn. */
	frame.gain = agc.on ? AUTO_BEST : gain < 0 ? 0 : gain;
	stream(line[0] == 'A');
	return true;
}

static bool command_health(const char *line)
{
	char o[400];

	if (strcmp(line, "XW_HEALTH?"))
		return false;
	health_line(o, sizeof(o));
	say(o, strlen(o));
	return true;
}

/* Allocate the large buffers. Return: false if the memory is not sufficient. */
static bool buffers_init(void)
{
	int16_t *zoom_window = calloc(ZOOM_N, sizeof(*zoom_window));

	zoom_out = calloc(1, sizeof(*zoom_out));
	zoom_sum = calloc(ZOOM_BINS, sizeof(*zoom_sum));
	fft_re = calloc(FFT_SIZE, sizeof(*fft_re));
	fft_im = calloc(FFT_SIZE, sizeof(*fft_im));
	turn_re = calloc(FFT_SIZE / 2, sizeof(*turn_re));
	turn_im = calloc(FFT_SIZE / 2, sizeof(*turn_im));
	window = calloc(FFT_SIZE, sizeof(*window));
	reversed = calloc(FFT_SIZE, sizeof(*reversed));
	if (!zoom_window || !zoom_out || !zoom_sum || !fft_re || !fft_im ||
	    !turn_re || !turn_im || !window || !reversed)
		return false;
	filter_init();
	sweep_init();
	zoom_init(zoom_window);
	return true;
}

/*
 * Start the receiver. The caller answers the host also if this fails, so that
 * the reason can be read, see health.c.
 */
static esp_err_t receiver_init(void)
{
	if (!buffers_init())
		return ESP_ERR_NO_MEM;
	antenna_init();
	return radio_init();
}

/* The sequence follows yet-another-esp32-sdr, see lines.c. */
void app_main(void)
{
	const bool may_start = health_start();
	esp_err_t err;

	ESP_ERROR_CHECK(lines_init());
	txq = calloc(1, sizeof(*txq));
	assert(txq); /* without it, there are no replies either */
	if (may_start) {
		err = receiver_init();
		if (err)
			health_error(err);
	}
	health_done();

	for (;;) {
		const char *line = lines_read();

		if (command_version(line) || command_health(line) ||
		    command_memory(line) || command_antenna(line) ||
		    !health_ready())
			continue;
		if (debug(line) || command_sweep(line) || command_zoom(line) ||
		    command_networks(line) || command_frames(line))
			continue;
		command_stream(line);
	}
}
