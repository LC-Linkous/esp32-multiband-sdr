// SPDX-License-Identifier: GPL-3.0-only
/*
 * Recording of raw I/Q samples, and decoding of such recordings.
 *
 * Permits repeated decoding of a signal without receiver and transmitter. The
 * data rate is 413 kB/s.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "decoders.h"
#include "demod.h"
#include "packets.h"
#include "record.h"
#include "voice.h"

#define MAGIC "SDRREC1\n"

/**
 * struct piece - file block, the file consists of MAGIC and such blocks
 * @middle: center frequency of the samples, kHz
 * @dial: tuned frequency, kHz
 * @iq: samples, 100 kS/s
 */
struct piece {
	double middle;
	double dial;
	int16_t iq[RECORD_SAMPLES][2];
};

static FILE *file;
static long pieces;

/* Return: false if the file cannot be created. */
bool record_start(const char *path)
{
	file = fopen(path, "wb");
	if (!file) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return false;
	}
	if (fputs(MAGIC, file) == EOF) {
		perror(path);
		fclose(file);
		file = NULL;
		return false;
	}
	return true;
}

/* No operation unless a recording is active. */
void record_samples(const int16_t iq[][2], double middle, double dial)
{
	struct piece p = { .middle = middle, .dial = dial };

	if (!file)
		return;
	memcpy(p.iq, iq, sizeof(p.iq));
	if (fwrite(&p, sizeof(p), 1, file) == 1) {
		pieces++;
		return;
	}
	perror("recording stopped");
	fclose(file);
	file = NULL;
}

void record_finish(void)
{
	if (!file)
		return;
	if (fclose(file))
		perror("recording incomplete");
	file = NULL;
	fprintf(stderr, "recorded %.1f s\n",
		(double)pieces * RECORD_SAMPLES / FS);
}

static void print_packet(FILE *out, const struct packet_entry *p,
			 double seconds)
{
	int i;

	fprintf(out, "%8.2f s  %.4f MHz  %s  %s%s\n", seconds, p->khz / 1e3,
		p->kind, p->info,
		p->crc == CRC_RIGHT ? "" : "  (CRC not verified or invalid)");
	if (p->text[0])
		fprintf(out, "            %s\n", p->text);
	if (p->has_place)
		fprintf(out, "            %.5f, %.5f\n", p->lat, p->lon);
	fprintf(out, "            ");
	for (i = 0; i < (p->bits + 7) / 8; i++)
		fprintf(out, "%02x", p->data[i]);
	fputc('\n', out);
}

/**
 * record_play() - decode a recording and print the packets
 * @path: recording
 * @wav: output file for decoded voice, "-": stdout, NULL: none. With "-", the
 *	packets are printed to stderr
 *
 * Return: 0, or 1 if a file cannot be opened or written, or if @path is not a
 * recording.
 */
int record_play(const char *path, const char *wav)
{
	const int16_t silence[RECORD_SAMPLES][2] = { { 0 } };
	char magic[sizeof(MAGIC)] = "";
	unsigned int shown = 0;
	struct piece p = { 0 };
	FILE *f = fopen(path, "rb");
	long n, rest = 2 * FS / RECORD_SAMPLES;
	uint32_t written = 0;
	FILE *sound = NULL;
	const bool pipe = wav && !strcmp(wav, "-");
	int16_t v;
	int failed;
	float a;

	if (!f) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return 1;
	}
	if (fread(magic, strlen(MAGIC), 1, f) != 1 || strcmp(magic, MAGIC)) {
		fprintf(stderr, "%s is not a recording\n", path);
		fclose(f);
		return 1;
	}
	if (wav) {
		sound = pipe ? wav_stdout() : fopen(wav, "wb");
		if (!sound) {
			perror(wav);
			fclose(f);
			return 1;
		}
		wav_header(sound, pipe ? WAV_ENDLESS : 0);
	}
	/* Append 2 s of zero samples to terminate calls and packets. */
	for (n = 0; rest; n++) {
		if (fread(&p, sizeof(p), 1, f) != 1) {
			memcpy(p.iq, silence, sizeof(p.iq));
			rest--;
		}
		decoders_feed(p.iq, RECORD_SAMPLES, p.middle, p.dial);
		while (sound && voice_sample(&a)) {
			v = audio_to_int(a);
			written += fwrite(&v, sizeof(v), 1, sound);
		}
		for (; shown < packet_log.n; shown++)
			print_packet(pipe ? stderr : stdout,
				     &packet_log.list[shown % PACKETS],
				     (double)n * RECORD_SAMPLES / FS);
	}
	fclose(f);
	if (sound) {
		if (!pipe) {
			rewind(sound);
			wav_header(sound, written);
		}
		failed = ferror(sound);
		if ((pipe ? fflush(sound) : fclose(sound)) || failed) {
			fprintf(stderr, "%s: write error\n", wav);
			return 1;
		}
		fprintf(stderr, "%.1f s of voice\n", (double)written / AUDIO);
	}
	fprintf(stderr, "%u packets\n", packet_log.n);
	return 0;
}
