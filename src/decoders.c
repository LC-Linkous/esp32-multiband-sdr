// SPDX-License-Identifier: GPL-3.0-only
/*
 * Dispatch to the decoders for the I/Q stream, common self-test.
 */
#include <stdlib.h>

#include "aprs.h"
#include "decoders.h"
#include "dmr.h"
#include "fsk.h"
#include "pocsag.h"
#include "remote_id.h"
#include "util.h"
#include "voice.h"
#include "wifi.h"

/* Reset the decoders that operate at the tuned frequency only. */
static void reset_dial(void)
{
	pocsag_reset();
	dmr_reset();
	aprs_reset();
}

/* Discard all state, required after retuning. */
void decoders_reset(void)
{
	fsk_reset();
	reset_dial();
}

/**
 * decoders_feed() - pass I/Q samples to all decoders
 * @iq: samples, 100 kS/s
 * @n: number of samples
 * @middle: center frequency of @iq, kHz
 * @dial: tuned frequency, kHz
 */
void decoders_feed(const int16_t iq[][2], int n, double middle, double dial)
{
	static double last;

	/* The tuned frequency can change while the LO is unchanged. */
	if (dial != last) {
		last = dial;
		reset_dial();
	}
	fsk_feed(iq, n, middle, dial);
	pocsag_feed(iq, n, middle, dial);
	dmr_feed(iq, n, middle, dial);
	aprs_feed(iq, n, middle, dial);
}

/* Return: number of failed tests. */
int decoders_test(void)
{
	static int (*const tests[])(void) = {
		fsk_test,   pocsag_test, dmr_test,	 aprs_test,
		voice_test, wifi_test,	 remote_id_test,
	};
	unsigned int i;
	int bad = 0;

	for (i = 0; i < ARRAY_SIZE(tests); i++) {
		/* The same noise, regardless of changes in the other tests. */
		srand(1);
		bad += tests[i]();
	}
	return bad;
}
