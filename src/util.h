/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Common helpers of the host program: text buffers, UTF-8, time.
 */
#ifndef _UTIL_H
#define _UTIL_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

/* Set by src/run and scripts/build-windows.sh. */
#ifndef VERSION
#define VERSION "built from source"
#endif

/* Compile-time check of the arguments against the format string. */
#ifndef __printf
#if defined(_WIN32) && !defined(__clang__)
#define __printf(a, b) __attribute__((__format__(gnu_printf, a, b)))
#else
#define __printf(a, b) __attribute__((__format__(printf, a, b)))
#endif
#endif

/**
 * struct text - append-only text in a buffer of fixed size
 * @buf: the buffer, NUL terminated after the first text_add()
 * @size: size of @buf, bytes
 * @len: length of the text, bytes, without the NUL
 */
struct text {
	char *buf;
	size_t size;
	size_t len;
};

void text_add(struct text *t, const char *fmt, ...) __printf(2, 3);

void text_add_quoted(struct text *t, const char *s);
int utf8_valid(const uint8_t *s, int n);

double seconds_now(void);
double unix_time(void);
double from_minutes(double v);
bool read_number(const char *s, double lo, double hi, double *out);

static inline double clamp(double v, double lo, double hi)
{
	return fmax(lo, fmin(hi, v));
}

static inline const char *json_bool(int v)
{
	return v ? "true" : "false";
}

#endif /* _UTIL_H */
