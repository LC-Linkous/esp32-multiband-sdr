/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Folder of the recordings: the default next to the program, or one that the
 * user has chosen on the page.
 */
#ifndef _FOLDER_H
#define _FOLDER_H

#include <stdbool.h>
#include <stddef.h>

#define FOLDER_MAX 1024

void folder_init(const char *program_dir);
bool folder_set(const char *wish, char *why, size_t size);
bool folder_get(char *dir);
bool folder_shown(char *dir);

#endif /* _FOLDER_H */
