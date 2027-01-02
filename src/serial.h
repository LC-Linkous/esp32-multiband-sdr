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

/**
 * struct serial_port - a port that may lead to a board
 * @path: device, on Windows COM and a number
 * @id: serial number of the USB device. That of the chip is its MAC address.
 *	Empty if unknown, always on macOS
 */
struct serial_port {
	char path[SERIAL_PATH];
	char id[32];
};

int serial_open(const char *path);
void serial_close(int fd);
bool serial_write(int fd, const void *data, size_t n);
size_t serial_waiting(int fd);
void serial_discard(int fd);
int serial_read(int fd, void *data, size_t size, int ms);
void serial_lines(int fd, bool dtr, bool rts);
int serial_list_other(struct serial_port *list, int max);
int serial_list(const char *port, struct serial_port *list, int max);

#endif /* _SERIAL_H */
