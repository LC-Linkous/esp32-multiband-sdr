/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Corrections of the crystals, one for each board.
 */
#ifndef _CRYSTAL_H
#define _CRYSTAL_H

#include <stdbool.h>

double crystal_load(const char *program_dir, const char *id);
bool crystal_save(const char *program_dir, const char *id, double ppm);

#endif /* _CRYSTAL_H */
