// SPDX-License-Identifier: GPL-3.0-only
/*
 * Audio output: sound device or WAV file.
 *
 * The main loop writes into a ring buffer, the thread of the audio device reads
 * from it. Single producer and single consumer, synchronized by two atomic
 * counters.
 */
#include <assert.h>
#include <math.h>

#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#endif
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <pthread.h>
#include <windows.h>
#include <mmsystem.h>
#endif
#ifdef __linux__
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#endif

#include "audio.h"
#include "board.h"
#include "demod.h"
#include "rtl_tcp.h"
#include "util.h"

#define RING 65536 /* samples, a power of two */
#define FILL (AUDIO / 8) /* target fill level, samples: 125 ms */
#define EXCESS (AUDIO / 2) /* fill level at which samples are dropped */

struct audio audio = { .volume = .7f };

static float ring[RING];
static atomic_uint head; /* total samples written */
static atomic_uint tail; /* total samples played */

/* Convert to 16 bits, saturating beyond full scale. */
int16_t audio_to_int(float v)
{
	return lrintf(fmaxf(-1, fminf(1, v)) * 32767);
}

/* Queue one sample. It is dropped if the ring is full. */
void audio_play(float sample)
{
	if (head - tail >= RING)
		return;
	ring[head % RING] = sample;
	head++;
}

/**
 * audio_follow_clock() - regulate the fill level of the ring
 *
 * Compensates the clock difference between the board and the audio device by
 * adjusting the resampling ratio by up to 0.2 %.
 */
void audio_follow_clock(void)
{
	static double average = FILL;
	const double have = fmin(head - tail, EXCESS);
	double error;

	average += (have - average) * .002;
	error = (average - FILL) / AUDIO;
	demod.rstep =
		(double)FS / AUDIO * (1 + clamp(error * .02, -.002, .002));
}

/* Take @n samples from the ring, called by the thread of the audio device. */
static void take_audio(int16_t *out, unsigned int n)
{
	static bool playing;
	unsigned int t = tail;
	unsigned int i;
	float v;

	/* Drop the excess, for example after a pause of the audio device. */
	if (head - t > EXCESS)
		t = head - FILL;
	/* After an underrun, wait for the target fill level. */
	if (!playing && head - t > FILL)
		playing = true;

	for (i = 0; i < n; i++) {
		if (playing && t == head) {
			playing = false;
			audio.holes++;
		}
		v = playing ? ring[t++ % RING] : 0;
		/* An rtl_tcp client produces its own audio. */
		if (audio.muted || audio.off || rtl_connected)
			v = 0;
		out[i] = audio_to_int(v * audio.volume);
	}
	tail = t;
}

#ifdef __APPLE__

/* Refill callback, runs in the thread of the audio queue. */
static void fill_buffer(void *user, AudioQueueRef queue,
			AudioQueueBufferRef buf)
{
	const unsigned int n = buf->mAudioDataBytesCapacity / 2;

	take_audio(buf->mAudioData, n);
	buf->mAudioDataByteSize = n * 2;
	AudioQueueEnqueueBuffer(queue, buf, 0, NULL);
}

bool audio_start(bool keep_trying)
{
	const AudioStreamBasicDescription format = {
		.mSampleRate = AUDIO,
		.mFormatID = kAudioFormatLinearPCM,
		.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger |
				kLinearPCMFormatFlagIsPacked,
		.mBytesPerPacket = 2,
		.mFramesPerPacket = 1,
		.mBytesPerFrame = 2,
		.mChannelsPerFrame = 1,
		.mBitsPerChannel = 16,
	};
	AudioQueueBufferRef buf;
	AudioQueueRef queue;
	int i;

	if (AudioQueueNewOutput(&format, fill_buffer, NULL, NULL, NULL, 0,
				&queue))
		return false;
	for (i = 0; i < 3; i++) {
		if (AudioQueueAllocateBuffer(queue, 1024 * 2, &buf))
			return false;
		fill_buffer(NULL, queue, buf);
	}
	return !AudioQueueStart(queue, NULL);
}

#elif defined(_WIN32)

#define BUFFERS 4
#define BUFFER_SAMPLES 1024 /* 21 ms */

static HWAVEOUT device;
static HANDLE played; /* event: a buffer has been played */

static void *audio_thread(void *arg)
{
	static int16_t data[BUFFERS][BUFFER_SAMPLES];
	static WAVEHDR buf[BUFFERS];
	int i;

	for (i = 0; i < BUFFERS; i++) {
		buf[i].lpData = (char *)data[i];
		buf[i].dwBufferLength = sizeof(data[i]);
		waveOutPrepareHeader(device, &buf[i], sizeof(buf[i]));
		buf[i].dwFlags |= WHDR_DONE;
	}
	for (;;) {
		for (i = 0; i < BUFFERS; i++) {
			if (!(buf[i].dwFlags & WHDR_DONE))
				continue;
			take_audio(data[i], BUFFER_SAMPLES);
			waveOutWrite(device, &buf[i], sizeof(buf[i]));
		}
		WaitForSingleObject(played, 100);
	}
	return arg;
}

bool audio_start(bool keep_trying)
{
	const WAVEFORMATEX format = {
		.wFormatTag = WAVE_FORMAT_PCM,
		.nChannels = 1,
		.nSamplesPerSec = AUDIO,
		.nAvgBytesPerSec = AUDIO * 2,
		.nBlockAlign = 2,
		.wBitsPerSample = 16,
	};
	pthread_t thread;

	played = CreateEventA(NULL, FALSE, FALSE, NULL);
	if (!played ||
	    waveOutOpen(&device, WAVE_MAPPER, &format, (DWORD_PTR)played, 0,
			CALLBACK_EVENT))
		return false;
	return !pthread_create(&thread, NULL, audio_thread, NULL);
}

#else

/*
 * Linux: another program plays the sound. This requires no library to build.
 * pacat talks to PipeWire and PulseAudio, and uses the output and the volume of
 * the desktop. aplay also works without them, but without a plugin for them, it
 * can take a different output, for example a monitor.
 */
#define CHUNK 480 /* 10 ms */
#define PIPE_SIZE 4096 /* bytes, 43 ms. The default would be 0.7 s */
#define TRY_AGAIN 3 /* s */

#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif

static const struct player {
	const char *name;
	const char *command;
} players[] = {
	{ "pacat", "exec pacat --playback --raw --format=s16le --channels=1 "
		   "--rate=48000 --latency-msec=150 "
		   "--client-name=esp32-multiband-sdr 2>/dev/null" },
	{ "aplay", "exec aplay -q -t raw -f S16_LE -c 1 -r 48000 "
		   "--buffer-time=200000 - 2>/dev/null" },
};

static FILE *player;

static bool play_chunk(void)
{
	int16_t data[CHUNK];

	take_audio(data, CHUNK);
	return fwrite(data, sizeof(data), 1, player) == 1;
}

/* Return: false if the program is missing, or ends at once. */
static bool start_player(const struct player *p, bool *exists)
{
	char test[60];

	snprintf(test, sizeof(test), "command -v %s >/dev/null 2>&1", p->name);
	if (system(test))
		return false;
	*exists = true;
	player = popen(p->command, "w");
	if (!player)
		return false;
	setvbuf(player, NULL, _IONBF, 0);
	fcntl(fileno(player), F_SETPIPE_SZ, PIPE_SIZE);
	/* Without a sound device, it ends, which closes the pipe. */
	if (play_chunk()) {
		usleep(300000);
		if (play_chunk())
			return true;
	}
	pclose(player);
	player = NULL;
	return false;
}

/* Try all players, the one after @last first. Return: its index, or -1. */
static int find_player(int last)
{
	const int n = ARRAY_SIZE(players);
	bool exists = false;
	int i, k;

	for (i = 1; i <= n; i++) {
		k = (last + i) % n;
		if (start_player(&players[k], &exists)) {
			audio.problem = NULL;
			fprintf(stderr, "sound: through %s, to the default output of the system\n",
				players[k].name);
			return k;
		}
	}
	audio.problem = exists ? "no sound device is active" :
				 "install alsa-utils";
	return -1;
}

/* Writing blocks while the pipe is full, which sets the pace. */
static void *audio_thread(void *arg)
{
	int now = player ? (int)(intptr_t)arg : -1;

	while (!quit) {
		if (player) {
			while (play_chunk())
				;
			pclose(player);
			player = NULL;
			if (quit)
				break;
			fputs("\nsound output ended, trying again\n", stderr);
		} else {
			sleep(TRY_AGAIN);
		}
		now = find_player(now);
	}
	return NULL;
}

bool audio_start(bool keep_trying)
{
	const int first = find_player(-1);
	pthread_t thread;

	static_assert(AUDIO == 48000, "see players");
	if (first < 0 && !keep_trying)
		return false;
	return !pthread_create(&thread, NULL, audio_thread,
			       (void *)(intptr_t)first);
}

#endif

/* Return: stdout, prepared for binary data. */
FILE *wav_stdout(void)
{
#ifdef _WIN32
	_setmode(_fileno(stdout), _O_BINARY);
#endif
	return stdout;
}

/**
 * wav_header() - write a WAV header: 48 kHz, mono, 16 bits
 * @f: output file
 * @samples: number of samples in the file
 */
void wav_header(FILE *f, uint32_t samples)
{
	const uint32_t bytes = samples * 2;
	const struct {
		char riff[4];
		uint32_t riff_size;
		char wave_fmt[8];
		uint32_t fmt_size;
		uint16_t format;
		uint16_t channels;
		uint32_t rate;
		uint32_t bytes_per_second;
		uint16_t bytes_per_frame;
		uint16_t bits;
		char data[4];
		uint32_t data_size;
	} header = {
		.riff = { 'R', 'I', 'F', 'F' },
		.riff_size = 36 + bytes,
		.wave_fmt = { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' },
		.fmt_size = 16,
		.format = 1,
		.channels = 1,
		.rate = AUDIO,
		.bytes_per_second = AUDIO * 2,
		.bytes_per_frame = 2,
		.bits = 16,
		.data = { 'd', 'a', 't', 'a' },
		.data_size = bytes,
	};

	static_assert(sizeof(header) == 44, "a WAV header has 44 bytes");
	fwrite(&header, sizeof(header), 1, f);
}
