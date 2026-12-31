/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Access to the USB serial port, for macOS, Linux and Windows. One port at a
 * time.
 */
#ifndef _SERIAL_H
#define _SERIAL_H

#include <stdbool.h>
#include <stddef.h>

#define SERIAL_PATH 256 /* bytes */

int serial_open(const char *path);
void serial_close(int fd);
bool serial_write(int fd, const void *data, size_t n);
int serial_read(int fd, void *data, size_t size, int ms);
int serial_list(const char *port, char list[][SERIAL_PATH], int max);

#endif /* _SERIAL_H */
