// SPDX-License-Identifier: GPL-3.0-only
/*
 * Check the table in tuning.h against the model in docs/oscillator-theory.md.
 */
#include <stdio.h>
#include <stdlib.h>

#include "../src/firmware/main/tuning.h"

#define IF_MHZ 4 /* distance of the signal from the LO */

/* Is @n = 4 a + b, or 4 a + 2 b, for a and b from 1, -3, 5, -7 ... */
static bool possible(int n, bool divider)
{
	int a, b;

	for (a = 1; abs(a) < 16; a = a > 0 ? -a - 2 : -a + 2) {
		for (b = 1; abs(b) < 32; b = b > 0 ? -b - 2 : -b + 2) {
			if (4 * a + (divider ? b : 2 * b) == n)
				return true;
		}
	}
	return false;
}

/* PLL frequency, kHz */
static double pll(const struct range *r, double mhz)
{
	return (mhz - (r->n > 0 ? IF_MHZ : -IF_MHZ)) * 6000 / abs(r->n);
}

int main(void)
{
	int i, hops = 0, bad = 0;

	for (i = 0; i < RANGES; i++) {
		const struct range *r = &ranges[i];
		const char *why = NULL;

		if (!possible(r->n, r->divider))
			why = "LO ratio is not possible with this divider";
		else if (pll(r, r->min) < PLL_MIN || pll(r, r->max) > PLL_MAX)
			why = "PLL out of range";
		else if (r->hops != (r->max - r->min + HOP - 1) / HOP)
			why = "wrong number of sections";
		else if (i && r->min < ranges[i - 1].max)
			why = "overlaps with the previous range";
		if (why) {
			printf("%d to %d MHz: %s\n", r->min, r->max, why);
			bad++;
		}
		hops += r->hops;
	}
	if (hops != HOPS) {
		printf("HOPS is %d, the sum is %d\n", HOPS, hops);
		bad++;
	}
	if (ranges[RANGES - 1].max * 1000 != DIAL_MAX) {
		printf("DIAL_MAX is not the end of the last range\n");
		bad++;
	}
	return bad != 0;
}
