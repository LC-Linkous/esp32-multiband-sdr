// SPDX-License-Identifier: GPL-3.0-only
/*
 * Recording of raw I/Q samples, and decoding of such recordings.
 *
 * Recordings made on the page are SigMF archives, see keep.c. They can be decoded
 * as well.
 *
 * Permits repeated decoding of a signal without receiver and transmitter. The
 * data rate is 413 kB/s.
 */
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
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

/**
 * struct source - recording that is being decoded
 * @file: the file, at the next samples
 * @sigmf: SigMF archive, otherwise blocks of struct piece
 * @left: number of samples that follow, SigMF only
 * @at: index of the next sample
 * @meta: description, contains the frequencies
 * @next: position in @meta after the last tuning that was read
 * @next_at: index of the sample from which that tuning applies
 * @middle: its center frequency, kHz
 * @dial: its tuned frequency, kHz
 */
struct source {
	FILE *file;
	bool sigmf;
	unsigned long long left;
	unsigned long long at;
	char *meta;
	const char *next;
	unsigned long long next_at;
	double middle;
	double dial;
};

/* Number that follows a name in the JSON. Return: false if there is none. */
static bool number_after(const char *p, const char *end, const char *name,
			 double *to)
{
	p = strstr(p, name);
	if (!p || (end && p > end))
		return false;
	p += strlen(name);
	p += strspn(p, " \t\r\n:");
	*to = strtod(p, NULL);
	return true;
}

/* Read the next tuning from the description. */
static void next_tuning(struct source *s)
{
	static const char start[] = "\"core:sample_start\"";
	const char *p = s->next ? strstr(s->next, start) : NULL, *end;
	double v;

	s->next_at = -1;
	s->next = NULL;
	if (!p)
		return;
	end = strchr(p, '}');
	if (number_after(p, end, start, &v))
		s->next_at = v;
	if (number_after(p, end, "\"core:frequency\"", &v))
		s->middle = s->dial = v / 1e3;
	if (number_after(p, end, "\"esp32mb:dial\"", &v))
		s->dial = v / 1e3;
	s->next = end;
}

#define TAR_BLOCK 512

/* Find both files of the archive. Return: false if it is not usable. */
static bool open_sigmf(struct source *s)
{
	char h[TAR_BLOCK + 1] = "";
	unsigned long long size, blocks;
	long data = -1, n;
	double rate = 0;

	rewind(s->file);
	while (fread(h, TAR_BLOCK, 1, s->file) == 1 && h[0]) {
		h[99] = 0;
		size = strtoull(h + 124, NULL, 8);
		blocks = (size + TAR_BLOCK - 1) / TAR_BLOCK;
		if (strstr(h, ".sigmf-data")) {
			data = ftell(s->file);
			s->left = size / 4;
		} else if (strstr(h, ".sigmf-meta") && !s->meta &&
			   size < 50000000) {
			s->meta = calloc(1, size + 1);
			n = ftell(s->file);
			if (!s->meta ||
			    fread(s->meta, 1, size, s->file) != size)
				return false;
			fseek(s->file, n, SEEK_SET);
		}
		if (blocks > LONG_MAX / TAR_BLOCK ||
		    fseek(s->file, blocks * TAR_BLOCK, SEEK_CUR))
			return false;
	}
	if (data < 0 || !s->meta || !strstr(s->meta, "\"ci16_le\"") ||
	    !number_after(s->meta, NULL, "\"core:sample_rate\"", &rate) ||
	    rate != FS)
		return false;
	s->next = s->meta;
	next_tuning(s);
	s->sigmf = true;
	return !fseek(s->file, data, SEEK_SET);
}

static bool open_source(struct source *s)
{
	char magic[sizeof(MAGIC)] = "";

	if (fread(magic, strlen(MAGIC), 1, s->file) != 1)
		return false;
	return !strcmp(magic, MAGIC) || open_sigmf(s);
}

/* Return: false at the end of the recording. */
static bool read_piece(struct source *s, struct piece *p)
{
	if (!s->sigmf)
		return fread(p, sizeof(*p), 1, s->file) == 1;
	if (s->left < RECORD_SAMPLES ||
	    fread(p->iq, sizeof(p->iq), 1, s->file) != 1)
		return false;
	while (s->next_at <= s->at) {
		p->middle = s->middle;
		p->dial = s->dial;
		next_tuning(s);
	}
	s->at += RECORD_SAMPLES;
	s->left -= RECORD_SAMPLES;
	return true;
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
	struct source source = { 0 };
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
	source.file = f;
	if (!open_source(&source)) {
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
		if (!read_piece(&source, &p)) {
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
	free(source.meta);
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
