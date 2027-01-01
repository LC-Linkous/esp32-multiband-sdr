// SPDX-License-Identifier: GPL-3.0-only
/*
 * Recordings that the user starts on the page: sound as WAV, raw I/Q samples as
 * SigMF archive.
 *
 * SigMF is the common format for recordings of radio signals, also used by
 * https://github.com/LC-Linkous/yet-another-esp32-sdr. The archive is a tar file
 * of the samples and a description in JSON. Here, the samples come first, so
 * that they can be written while they arrive. The length in front of them is
 * entered at the end.
 *
 * All functions are called by the main loop.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#define make_dir(path) _mkdir(path)
#else
#define make_dir(path) mkdir(path, 0777)
#endif

#include "audio.h"
#include "demod.h"
#include "keep.h"
#include "util.h"

#define BYTES_MAX 4e9 /* WAV has 32-bit lengths. Raw samples: 2.7 h */
#define TAR_BLOCK 512
#define PLACES_MAX 100000

/**
 * struct place - part of a recording with one tuning
 * @at: index of its first sample
 * @center: center frequency of the samples, kHz
 * @dial: tuned frequency, kHz
 * @when: start time, seconds since 1970
 */
struct place {
	uint64_t at;
	double center;
	double dial;
	double when;
};

static struct keep {
	FILE *file;
	uint64_t samples;
	struct keep_status status;
} keeps[KEEPS];

static struct place *places;
static int place_count;

static int sample_size(int kind)
{
	return kind == KEEP_IQ ? 4 : 2;
}

static void fail(struct keep *k, const char *why)
{
	snprintf(k->status.problem, sizeof(k->status.problem), "%s", why);
	fprintf(stderr, "\nrecording: %s\n", why);
}

static void tar_header(FILE *f, const char *name, uint64_t size)
{
	char h[TAR_BLOCK] = { 0 };
	unsigned int sum = 0;
	int i;

	snprintf(h, 100, "%s", name);
	snprintf(h + 100, 8, "0000644");
	snprintf(h + 108, 8, "0000000");
	snprintf(h + 116, 8, "0000000");
	snprintf(h + 124, 12, "%011llo", (unsigned long long)size);
	snprintf(h + 136, 12, "%011llo", (unsigned long long)time(NULL));
	memset(h + 148, ' ', 8);
	h[156] = '0';
	memcpy(h + 257, "ustar\00000", 8);
	for (i = 0; i < TAR_BLOCK; i++)
		sum += (unsigned char)h[i];
	snprintf(h + 148, 8, "%06o", sum);
	fwrite(h, sizeof(h), 1, f);
}

static void tar_pad(FILE *f, uint64_t size)
{
	static const char zeros[TAR_BLOCK];

	fwrite(zeros, 1, (TAR_BLOCK - size % TAR_BLOCK) % TAR_BLOCK, f);
}

/* Name of a file in the archive: as the archive, with another ending. */
static void part_name(const struct keep *k, const char *end, char *to,
		      size_t size)
{
	const char *name = k->status.name;

	snprintf(to, size, "%.*s.%s", (int)(strrchr(name, '.') - name), name,
		 end);
}

/**
 * keep_start() - start a recording
 * @kind: KEEP_...
 * @dir: folder, created if it does not exist
 * @khz: tuned frequency, for the name
 * @mode: for the name
 */
void keep_start(int kind, const char *dir, double khz, const char *mode)
{
	struct keep *k = &keeps[kind];
	char path[4200], when[20], part[100], why[150];
	const time_t now = time(NULL);

	if (k->file)
		return;
	memset(&k->status, 0, sizeof(k->status));
	k->samples = 0;
	make_dir(dir);
	strftime(when, sizeof(when), "%Y%m%d-%H%M%S", localtime(&now));
	snprintf(k->status.name, sizeof(k->status.name), "%s-%s-%.3fMHz-%s.%s",
		 kind == KEEP_IQ ? "iq" : "sound", when, khz / 1e3, mode,
		 kind == KEEP_IQ ? "sigmf" : "wav");
	snprintf(path, sizeof(path), "%s/%s", dir, k->status.name);
	k->file = fopen(path, "wb");
	if (!k->file) {
		snprintf(why, sizeof(why), "cannot create the file: %s",
			 strerror(errno));
		fail(k, why);
		k->status.name[0] = 0;
		return;
	}
	if (kind == KEEP_IQ) {
		place_count = 0;
		part_name(k, "sigmf-data", part, sizeof(part));
		tar_header(k->file, part, 0);
	} else {
		wav_header(k->file, 0);
	}
	k->status.on = true;
}

static void describe_place(struct text *t, const struct place *p)
{
	const time_t whole = p->when;
	char when[32];

	strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%S", gmtime(&whole));
	text_add(t,
		 "{\"core:sample_start\":%llu,\"core:frequency\":%.3f,\"core:datetime\":\"%s.%03dZ\",\"esp32mb:dial\":%.3f}",
		 (unsigned long long)p->at, p->center * 1e3, when,
		 (int)((p->when - whole) * 1000), p->dial * 1e3);
}

/* Write the description behind the samples, and the lengths of both. */
static void finish_iq(struct keep *k)
{
	const uint64_t size = k->samples * sample_size(KEEP_IQ);
	char part[100];
	FILE *f = k->file;
	struct text t = { .size = 1000 + place_count * 200 };
	int i;

	t.buf = malloc(t.size);
	if (!t.buf) {
		fail(k, "no memory for the description of the recording");
		return;
	}
	text_add(&t,
		 "{\"global\":{\"core:datatype\":\"ci16_le\",\"core:sample_rate\":%d,\"core:version\":\"1.0.0\",\"core:recorder\":\"esp32-multiband-sdr %s\",\"core:description\":\"I/Q samples of an ESP32-C6. esp32mb:dial is the tuned frequency\",\"core:extensions\":[{\"name\":\"esp32mb\",\"version\":\"1.0.0\",\"optional\":true}]},\n\"captures\":[",
		 FS, VERSION);
	for (i = 0; i < place_count; i++) {
		text_add(&t, i ? ",\n" : "\n");
		describe_place(&t, &places[i]);
	}
	text_add(&t, "],\n\"annotations\":[]}\n");

	tar_pad(f, size);
	part_name(k, "sigmf-meta", part, sizeof(part));
	tar_header(f, part, t.len);
	fwrite(t.buf, 1, t.len, f);
	tar_pad(f, t.len);
	free(t.buf);
	/* End of the archive: two empty blocks. */
	for (i = 0; i < 2 * TAR_BLOCK; i++)
		putc(0, f);
	rewind(f);
	part_name(k, "sigmf-data", part, sizeof(part));
	tar_header(f, part, size);
}

void keep_stop(int kind)
{
	struct keep *k = &keeps[kind];
	bool bad;

	if (!k->file)
		return;
	if (kind == KEEP_IQ) {
		finish_iq(k);
	} else {
		rewind(k->file);
		wav_header(k->file, k->samples);
	}
	bad = ferror(k->file);
	if (fclose(k->file) || bad)
		fail(k, "the file is incomplete. Is the disk full?");
	k->file = NULL;
	k->status.on = false;
}

/* No operation unless the recording is active. */
void keep_sound(int16_t v)
{
	struct keep *k = &keeps[KEEP_SOUND];

	if (k->file)
		k->samples += fwrite(&v, sizeof(v), 1, k->file);
}

/* No operation unless the recording is active. @center, @dial: kHz */
void keep_iq(const int16_t iq[][2], int n, double center, double dial)
{
	struct keep *k = &keeps[KEEP_IQ];
	struct place *p = place_count ? &places[place_count - 1] : NULL;

	if (!k->file)
		return;
	if (!p || p->center != center || p->dial != dial) {
		if (!places)
			places = malloc(PLACES_MAX * sizeof(*places));
		if (!places || place_count == PLACES_MAX) {
			fail(k, "stopped, the frequency was changed too often");
			keep_stop(KEEP_IQ);
			return;
		}
		places[place_count++] = (struct place){
			.at = k->samples,
			.center = center,
			.dial = dial,
			.when = unix_time(),
		};
	}
	k->samples += fwrite(iq, sizeof(iq[0]), n, k->file);
}

/* End recordings that are too long, or that cannot be written. */
void keep_check(void)
{
	struct keep *k;
	int i;

	for (i = 0; i < KEEPS; i++) {
		k = &keeps[i];
		if (!k->file)
			continue;
		if (ferror(k->file)) {
			keep_stop(i);
		} else if ((double)k->samples * sample_size(i) > BYTES_MAX) {
			fail(k, "ended at the maximum size of 4 GB");
			keep_stop(i);
		}
	}
}

struct keep_status keep_status(int kind)
{
	struct keep_status s = keeps[kind].status;

	s.seconds = (double)keeps[kind].samples /
		    (kind == KEEP_IQ ? FS : AUDIO);
	s.bytes = (double)keeps[kind].samples * sample_size(kind);
	return s;
}
