/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Differences between the socket functions of Windows and the other systems.
 */
#ifndef _NET_H
#define _NET_H

#include <stdbool.h>
#include <stddef.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

bool net_start(void);
void net_close(int fd);
void net_error(const char *what);
void net_option(int fd, int level, int name, int value);
void net_timeout(int fd, int seconds);
int net_send(int fd, const void *data, size_t n);
int net_send_now(int fd, const void *data, size_t n);
bool net_receive_all(int fd, void *data, size_t n);

int listen_on(int port, bool everyone, int backlog);

#endif /* _NET_H */
