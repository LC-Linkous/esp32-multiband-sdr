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

#include "audio.h"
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

#ifdef __APPLE__

/* Refill callback, runs in the thread of the audio queue. */
static void fill_buffer(void *user, AudioQueueRef queue,
			AudioQueueBufferRef buf)
{
	static bool playing;
	const unsigned int n = buf->mAudioDataBytesCapacity / 2;
	int16_t *out = buf->mAudioData;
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
		if (audio.muted || rtl_connected)
			v = 0;
		out[i] = audio_to_int(v * audio.volume);
	}
	tail = t;
	buf->mAudioDataByteSize = n * 2;
	AudioQueueEnqueueBuffer(queue, buf, 0, NULL);
}

bool audio_start(void)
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

#else

/* Not implemented. Use a pipe: ./run -w - 2437 fm | aplay */
bool audio_start(void)
{
	return false;
}

#endif /* __APPLE__ */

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
