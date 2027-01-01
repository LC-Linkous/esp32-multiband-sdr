// SPDX-License-Identifier: GPL-3.0-only
/*
 * Common helpers of the host program: text buffers, UTF-8, time.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "util.h"

/**
 * text_add() - append formatted text
 * @t: destination
 * @fmt: format as for printf()
 *
 * Text exceeding the buffer is truncated.
 */
void text_add(struct text *t, const char *fmt, ...)
{
	size_t room = t->size - t->len;
	va_list args;
	int n;

	va_start(args, fmt);
	n = vsnprintf(t->buf + t->len, room, fmt, args);
	va_end(args);

	if (n < 0)
		return;
	t->len += (size_t)n < room ? (size_t)n : room - 1;
}

/* Append a JSON string body. @s must not contain control characters. */
void text_add_quoted(struct text *t, const char *s)
{
	for (; *s; s++)
		text_add(t, *s == '"' || *s == '\\' ? "\\%c" : "%c", *s);
}

/**
 * utf8_valid() - check one UTF-8 sequence
 * @s: first byte
 * @n: bytes available, at least 1
 *
 * Return: length of the sequence, 1 to 4 bytes, or 0 if it is invalid.
 */
int utf8_valid(const uint8_t *s, int n)
{
	int len, i;

	if (s[0] < 0x80)
		return 1;
	if (s[0] >= 0xc2 && s[0] < 0xe0)
		len = 2;
	else if (s[0] >= 0xe0 && s[0] < 0xf0)
		len = 3;
	else if (s[0] >= 0xf0 && s[0] < 0xf5)
		len = 4;
	else
		return 0;
	if (len > n)
		return 0;
	/* Overlong encodings, surrogates, values above U+10FFFF. */
	if ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] > 0x9f) ||
	    (s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] > 0x8f))
		return 0;
	for (i = 1; i < len; i++) {
		if ((s[i] & 0xc0) != 0x80)
			return 0;
	}
	return len;
}

/**
 * seconds_now() - monotonic time
 *
 * Return: seconds since an unspecified epoch.
 */
double seconds_now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* Wall clock time, seconds since 1970-01-01 UTC. */
double unix_time(void)
{
	struct timeval t;

	gettimeofday(&t, NULL);
	return t.tv_sec + t.tv_usec / 1e6;
}

/* Convert NMEA 0183 ddmm.mm to degrees: 5920.5 is 59 deg 20.5 min. */
double from_minutes(double v)
{
	const double degrees = floor(v / 100);

	return degrees + (v - degrees * 100) / 60;
}

/* Return: false unless @s is a number from @lo to @hi. Rejects NaN. */
bool read_number(const char *s, double lo, double hi, double *out)
{
	char *end;

	*out = strtod(s, &end);
	return end != s && !*end && *out >= lo && *out <= hi;
}
