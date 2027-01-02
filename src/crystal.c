// SPDX-License-Identifier: GPL-3.0-only
/*
 * Corrections of the crystals, one for each board. Kept in the file crystal.txt
 * next to the program: lines with the serial number of the board and the
 * correction in ppm. macOS does not tell the number, all boards are "-" there.
 */
#include <stdio.h>
#include <string.h>

#include "crystal.h"

#define BOARDS 64

struct entry {
	char id[32];
	double ppm;
};

static int read_all(const char *path, struct entry *list)
{
	FILE *f = fopen(path, "r");
	int n = 0;

	while (f && n < BOARDS &&
	       fscanf(f, "%31s %lf", list[n].id, &list[n].ppm) == 2) {
		if (list[n].ppm >= -200 && list[n].ppm <= 200)
			n++;
	}
	if (f)
		fclose(f);
	return n;
}

/* Return: correction of this board, ppm, 0 if it is not known. */
double crystal_load(const char *program_dir, const char *id)
{
	struct entry list[BOARDS];
	char path[1200];
	int i, n;

	snprintf(path, sizeof(path), "%s/crystal.txt", program_dir);
	n = read_all(path, list);
	for (i = 0; i < n; i++) {
		if (!strcmp(list[i].id, *id ? id : "-"))
			return list[i].ppm;
	}
	return 0;
}

/* @ppm: 0 removes the entry. Return: false if it cannot be written. */
bool crystal_save(const char *program_dir, const char *id, double ppm)
{
	struct entry list[BOARDS];
	char path[1200];
	bool good;
	FILE *f;
	int i, n;

	if (!*id)
		id = "-";
	snprintf(path, sizeof(path), "%s/crystal.txt", program_dir);
	n = read_all(path, list);
	f = fopen(path, "w");
	if (!f)
		return false;
	for (i = 0; i < n; i++) {
		if (strcmp(list[i].id, id))
			fprintf(f, "%s %.2f\n", list[i].id, list[i].ppm);
	}
	if (ppm)
		fprintf(f, "%s %.2f\n", id, ppm);
	good = !ferror(f);
	return !fclose(f) && good;
}
