// SPDX-License-Identifier: GPL-3.0-only
/*
 * Server for the rtl_tcp protocol, for gqrx, SDR++ and other SDR programs.
 *
 * Sends 8 bit I/Q at the sample rate requested by the client. Only the center
 * 100 kHz carry a signal. One client at a time.
 */
#include <complex.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "board.h"
#include "demod.h"
#include "net.h"
#include "rtl_tcp.h"
#include "util.h"
#include "web.h"

#define RATE_USUAL 2048000
#define RATE_MAX 3200000

#define UP_TAPS 32 /* input samples per output sample */
#define UP_STEPS 1024 /* positions between two input samples */

/* Supported commands, numbers as defined by rtl_tcp. */
enum {
	RTL_FREQUENCY = 1,
	RTL_RATE = 2,
	RTL_GAIN_MODE = 3,
	RTL_GAIN = 4,
	RTL_PPM = 5,
	RTL_GAIN_STEP = 13,
};

/**
 * struct rtl - client connection and its resampler
 * @x: last input samples, stored twice for contiguous access
 * @lock: protects all other members
 * @fd: client socket, -1: not connected
 * @rate: output sample rate, S/s
 * @pos: time of the next output sample, in input samples
 * @turn: phase of the frequency shift, cycles
 * @at: write index into @x
 * @n: number of bytes in @out
 * @out: data not sent yet
 */
static struct {
	float complex x[2 * UP_TAPS];
	pthread_mutex_t lock;
	int fd;
	double rate;
	double pos;
	double turn;
	int at;
	size_t n;
	uint8_t out[1 << 20];
} rtl = {
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.fd = -1,
	.rate = RATE_USUAL,
};

atomic_bool rtl_connected;

static float up_filter[UP_STEPS][UP_TAPS];

static uint8_t to_byte(float v)
{
	v = v / 8 + 127.5f;
	if (v < 0)
		return 0;
	if (v > 255)
		return 255;
	return lrintf(v);
}

/* Send without blocking, keep the remainder. */
static void send_waiting(void)
{
	ssize_t n;

	if (!rtl.n)
		return;
	n = net_send_now(rtl.fd, rtl.out, rtl.n);
	if (n <= 0)
		return;
	rtl.n -= n;
	memmove(rtl.out, rtl.out + n, rtl.n);
}

/* Interpolate one output sample at @rtl.pos. */
static void put_sample(void)
{
	const float *h = up_filter[(int)(rtl.pos * UP_STEPS)];
	const float *x = (const float *)(rtl.x + rtl.at);
	float re = 0, im = 0;
	int i;

	for (i = 0; i < UP_TAPS; i++) {
		re += h[i] * x[2 * i];
		im += h[i] * x[2 * i + 1];
	}
	rtl.out[rtl.n++] = to_byte(re);
	rtl.out[rtl.n++] = to_byte(im);
}

/**
 * rtl_feed() - pass samples to the client
 * @iq: I/Q samples at 100 kS/s
 * @n: number of samples
 * @off: offset of the tuned frequency from the center of @iq, kHz
 * @silent: send zero samples, to maintain the sample rate
 */
void rtl_feed(const int16_t iq[][2], int n, double off, bool silent)
{
	float complex s;
	size_t most;
	int i;

	pthread_mutex_lock(&rtl.lock);
	if (rtl.fd < 0)
		goto unlock;

	/* Buffer full because of a slow client: drop the whole block. */
	most = (size_t)(n * rtl.rate / FS + 2) * 2;
	if (rtl.n + most > sizeof(rtl.out))
		n = 0;

	for (i = 0; i < n; i++) {
		s = iq[i][0] + I * iq[i][1];
		s *= (float complex)cexp(-2 * M_PI * I * rtl.turn);
		if (silent)
			s = 0;
		rtl.x[rtl.at] = s;
		rtl.x[rtl.at + UP_TAPS] = s;
		rtl.at = (rtl.at + 1) % UP_TAPS;
		rtl.turn += off * 1e3 / FS;
		rtl.turn -= floor(rtl.turn);
		for (; rtl.pos < 1; rtl.pos += FS / rtl.rate)
			put_sample();
		rtl.pos -= 1;
	}
	send_waiting();
unlock:
	pthread_mutex_unlock(&rtl.lock);
}

static void set_rate(uint32_t rate)
{
	if (rate < FS || rate > RATE_MAX)
		return;
	pthread_mutex_lock(&rtl.lock);
	rtl.rate = rate;
	/* Drop pending data, except the Q byte of a partly sent sample. */
	rtl.n &= 1;
	pthread_mutex_unlock(&rtl.lock);
}

/* @gain: gain index of the board, 0 to 79. */
static void set_gain(double gain)
{
	web.set.gain = lround(clamp(gain, 0, 79));
	web.changed |= SET_GAIN;
}

/* Settings are passed through @web, as those from the web page. */
static void take_command(int cmd, uint32_t v)
{
	if (cmd == RTL_RATE) {
		set_rate(v);
		return;
	}

	pthread_mutex_lock(&web_lock);
	switch (cmd) {
	case RTL_FREQUENCY:
		if (!in_range(v / 1e3))
			break;
		web.set.khz = v / 1e3;
		web.set.scan = 0;
		web.set.job = 0;
		web.changed |= SET_KHZ | SET_SCAN | SET_JOB;
		break;
	case RTL_GAIN_MODE:
		if (v)
			break;
		web.set.gain = -1;
		web.changed |= SET_GAIN;
		break;
	case RTL_GAIN:
		/* Unit 0.1 dB, maximum 42 dB. */
		set_gain((int32_t)v * 79 / 420.);
		break;
	case RTL_GAIN_STEP:
		/* Index 0 to 13, see the header sent on connection. */
		set_gain(v * 79 / 13.);
		break;
	case RTL_PPM:
		if ((int32_t)v < -200 || (int32_t)v > 200)
			break;
		web.ppm = (int32_t)v;
		web.changed |= SET_PPM;
		break;
	}
	pthread_mutex_unlock(&web_lock);
}

static void set_client(int fd)
{
	pthread_mutex_lock(&rtl.lock);
	if (fd >= 0) {
		rtl.rate = RATE_USUAL;
		rtl.n = 0;
		rtl.pos = 0;
	}
	rtl.fd = fd;
	rtl_connected = fd >= 0;
	pthread_mutex_unlock(&rtl.lock);
}

/*
 * Web pages can send requests to any local port. Their bytes would be taken for
 * commands: recognize HTTP and TLS by the first bytes. @b: first command.
 */
static bool is_browser(const uint8_t *b)
{
	static const char *const methods[] = {
		"GET ", "POST", "HEAD", "PUT ", "OPTI", "DELE", "PATC", "CONN",
	};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(methods); i++) {
		if (!memcmp(b, methods[i], 4))
			return true;
	}
	return b[0] == 0x16 && b[1] == 3;
}

/* Serve one client until it disconnects. */
static void serve(int fd)
{
	/* Tuner type 1, E4000: gqrx then allows up to 2200 MHz. */
	static const uint8_t hello[12] = {
		'R', 'T', 'L', '0', 0, 0, 0, 1, 0, 0, 0, 14,
	};
	uint8_t b[5];
	bool first = true;

	net_option(fd, IPPROTO_TCP, TCP_NODELAY, 1);
	net_option(fd, SOL_SOCKET, SO_KEEPALIVE, 1);
	net_option(fd, SOL_SOCKET, SO_SNDBUF, 1 << 20);
	if (net_send(fd, hello, sizeof(hello)) != sizeof(hello))
		return;

	set_client(fd);
	while (net_receive_all(fd, b, sizeof(b))) {
		if (first && is_browser(b))
			break;
		first = false;
		take_command(b[0], (uint32_t)b[1] << 24 | b[2] << 16 |
					   b[3] << 8 | b[4]);
	}
	set_client(-1);
}

static atomic_bool busy;

static void *client_thread(void *arg)
{
	const int fd = (int)(intptr_t)arg;

	serve(fd);
	net_close(fd);
	busy = false;
	return NULL;
}

static void *rtl_thread(void *arg)
{
	const int listener = (int)(intptr_t)arg;
	pthread_attr_t attr;
	pthread_t thread;
	int fd;

	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

	for (;;) {
		fd = accept(listener, NULL, NULL);
		if (fd < 0) {
			usleep(10000);
			continue;
		}
		if (busy) {
			fputs("\nrtl_tcp: second client rejected, there is one already\n",
			      stderr);
			net_close(fd);
			continue;
		}
		busy = true;
		if (pthread_create(&thread, &attr, client_thread,
				   (void *)(intptr_t)fd)) {
			net_close(fd);
			busy = false;
		}
	}
	return NULL;
}

static void up_filter_init(void)
{
	double t, sinc;
	int step, i;

	for (step = 0; step < UP_STEPS; step++) {
		for (i = 0; i < UP_TAPS; i++) {
			t = i - (UP_TAPS / 2 - 1) - (double)step / UP_STEPS;
			sinc = fabs(t) > .000000001 ?
				       sin(M_PI * t) / (M_PI * t) :
				       1;
			up_filter[step][i] = sinc * kaiser(t / (UP_TAPS / 2));
		}
	}
}

/* Return: true if a local server accepts connections on this port. */
static bool port_taken(int port)
{
	const struct sockaddr_in a = {
		.sin_family = AF_INET,
		.sin_port = htons(port),
		.sin_addr.s_addr = htonl(INADDR_LOOPBACK),
	};
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	const bool taken = !connect(fd, (const struct sockaddr *)&a, sizeof(a));

	net_close(fd);
	return taken;
}

/**
 * rtl_start() - start the server in a separate thread
 * @port: TCP port, default 1234
 * @everyone: accept connections from the network, not only from localhost
 *
 * The server is optional: errors are printed, but not returned.
 */
void rtl_start(int port, bool everyone)
{
	pthread_t thread;
	int fd;

	up_filter_init();

	/*
	 * bind() can succeed although another server uses the port on the
	 * loopback address. That server would then get the connections.
	 */
	if (port_taken(port)) {
		fprintf(stderr,
			"port %d is in use, rtl_tcp server disabled, select another with -T\n",
			port);
		return;
	}
	fd = listen_on(port, everyone, 1);
	if (fd < 0 ||
	    pthread_create(&thread, NULL, rtl_thread, (void *)(intptr_t)fd)) {
		fputs("rtl_tcp server disabled\n", stderr);
		if (fd >= 0)
			net_close(fd);
		return;
	}
	fprintf(stderr, "for gqrx: rtl_tcp=127.0.0.1:%d\n", port);
}
