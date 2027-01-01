// SPDX-License-Identifier: GPL-3.0-only
/*
 * Folder of the recordings: the default next to the program, or one that the
 * user has chosen on the page.
 *
 * The choice is kept in a text file next to the program, in UTF-8. On Windows,
 * file names of the C library are in the code page of the system instead, so
 * there are two forms of each path.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define make_dir(path) _mkdir(path)
#else
#define make_dir(path) mkdir(path, 0777)
#endif

#include "folder.h"

/* As long as the name of a recording, because Windows limits the path. */
#define TEST_NAME "test-20270101-000000-0000.000MHz-nfm.sigmf"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char standard[FOLDER_MAX]; /* path for the C library */
static char chosen[FOLDER_MAX];	  /* the same. Empty: use @standard */
static char note[FOLDER_MAX];	  /* file with the choice */

/**
 * convert() - change the character set of a path
 * @from: the path
 * @to: buffer of FOLDER_MAX bytes
 * @utf8: true: from UTF-8 to that of the C library, false: the reverse
 *
 * Return: false if it is too long, or has characters that do not exist there.
 */
static bool convert(const char *from, char *to, bool utf8)
{
#ifdef _WIN32
	wchar_t wide[FOLDER_MAX];
	BOOL lossy = FALSE;

	if (!MultiByteToWideChar(utf8 ? CP_UTF8 : CP_ACP, MB_ERR_INVALID_CHARS,
				 from, -1, wide, FOLDER_MAX))
		return false;
	if (utf8 && GetACP() != CP_UTF8)
		return WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, wide,
					   -1, to, FOLDER_MAX, NULL, &lossy) &&
		       !lossy;
	return WideCharToMultiByte(CP_UTF8, 0, wide, -1, to, FOLDER_MAX, NULL,
				   NULL);
#else
	return snprintf(to, FOLDER_MAX, "%s", from) < FOLDER_MAX;
#endif
}

static bool is_absolute(const char *path)
{
#ifdef _WIN32
	return (path[0] && path[1] == ':' &&
		(path[2] == '\\' || path[2] == '/')) ||
	       !strncmp(path, "\\\\", 2);
#else
	return path[0] == '/';
#endif
}

/* Remove spaces, and the quotation marks of "Copy as path" in Windows. */
static bool tidy(const char *wish, char *to)
{
	const char *const around = " \t\r\n\"";
	const char *home = "";
	size_t n;

	wish += strspn(wish, around);
	n = strlen(wish);
	while (n && strchr(around, wish[n - 1]))
		n--;
#ifndef _WIN32
	if (n && wish[0] == '~' && (n == 1 || wish[1] == '/')) {
		home = getenv("HOME");
		if (!home)
			return false;
		wish++;
		n--;
	}
#endif
	return snprintf(to, FOLDER_MAX, "%s%.*s", home, (int)n, wish) <
	       FOLDER_MAX;
}

/* Create the folder if necessary, and a file in it. */
static bool is_usable(const char *dir, char *why, size_t size)
{
	char path[FOLDER_MAX + sizeof(TEST_NAME) + 1];
	struct stat st;
	FILE *f;

	make_dir(dir);
	if (stat(dir, &st)) {
		snprintf(why, size, "This folder cannot be found or created.");
		return false;
	}
	if (!S_ISDIR(st.st_mode)) {
		snprintf(why, size, "This is a file, not a folder.");
		return false;
	}
	snprintf(path, sizeof(path), "%s/%s", dir, TEST_NAME);
	f = fopen(path, "wb");
	if (!f) {
		snprintf(why, size, "Cannot write to this folder: %s.",
			 strerror(errno));
		return false;
	}
	fclose(f);
	remove(path);
	return true;
}

/* @path: UTF-8. Empty: the default, without a file. */
static bool write_note(const char *path)
{
	bool good;
	FILE *f;

	if (!*path)
		return !remove(note) || errno == ENOENT;
	f = fopen(note, "wb");
	if (!f)
		return false;
	good = fprintf(f, "%s\n", path) > 0;
	return !fclose(f) && good;
}

/**
 * folder_set() - choose the folder
 * @wish: absolute path in UTF-8, as typed. Empty: the default
 * @why: the reason if it is refused, for the user
 * @size: size of @why
 *
 * Return: false if the folder cannot be used. The previous one is kept then.
 */
bool folder_set(const char *wish, char *why, size_t size)
{
	char path[FOLDER_MAX], native[FOLDER_MAX] = "";

	if (!tidy(wish, path)) {
		snprintf(why, size, "This path is too long.");
		return false;
	}
	if (*path) {
		if (!is_absolute(path)) {
			snprintf(why, size, "Enter the full path, for example %s.",
#ifdef _WIN32
				 "D:\\Recordings"
#else
				 "/home/me/recordings or ~/recordings"
#endif
			);
			return false;
		}
		if (!convert(path, native, true)) {
			snprintf(why, size,
				 "This path has characters that do not work here. Choose a folder with a simpler name.");
			return false;
		}
		if (!is_usable(native, why, size))
			return false;
	}
	pthread_mutex_lock(&lock);
	memcpy(chosen, native, sizeof(chosen));
	pthread_mutex_unlock(&lock);
	if (!write_note(path))
		fprintf(stderr,
			"\nthe folder for recordings is used until the program ends, cannot write %s\n",
			note);
	return true;
}

/**
 * folder_init() - set the default and read the choice
 * @program_dir: folder of the program, in the form of the C library
 *
 * The chosen folder is not checked: it can be on a disk that is connected later.
 */
void folder_init(const char *program_dir)
{
	char path[FOLDER_MAX] = "";
	FILE *f;

	snprintf(standard, sizeof(standard), "%s/recordings", program_dir);
	snprintf(note, sizeof(note), "%s/recordings-folder.txt", program_dir);
	f = fopen(note, "rb");
	if (!f)
		return;
	if (fgets(path, sizeof(path), f)) {
		path[strcspn(path, "\r\n")] = 0;
		if (!is_absolute(path) || !convert(path, chosen, true))
			*chosen = 0;
	}
	fclose(f);
}

/**
 * folder_get() - present folder, as a path for the C library
 * @dir: buffer of FOLDER_MAX bytes
 *
 * Return: true if it is the default.
 */
bool folder_get(char *dir)
{
	bool is_standard;

	pthread_mutex_lock(&lock);
	is_standard = !*chosen;
	snprintf(dir, FOLDER_MAX, "%s", is_standard ? standard : chosen);
	pthread_mutex_unlock(&lock);
	return is_standard;
}

/* The same in UTF-8, as the user would write it. */
bool folder_shown(char *dir)
{
	char native[FOLDER_MAX];
	const bool is_standard = folder_get(native);

	if (!convert(native, dir, false))
		*dir = 0;
#ifdef _WIN32
	for (; *dir; dir++) {
		if (*dir == '/')
			*dir = '\\';
	}
#endif
	return is_standard;
}
