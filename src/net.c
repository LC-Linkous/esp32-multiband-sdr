// SPDX-License-Identifier: GPL-3.0-only
/*
 * Differences between the socket functions of Windows and the other systems.
 *
 * Windows has a separate type for sockets, but its values fit into an int.
 */
#include <signal.h>
#include <stdio.h>

#include "net.h"

#ifdef _WIN32

/* Call before any other function. Return: false if there is no network. */
bool net_start(void)
{
	WSADATA data;

	return !WSAStartup(MAKEWORD(2, 2), &data);
}

void net_close(int fd)
{
	closesocket(fd);
}

/* Print the last error of a socket function. */
void net_error(const char *what)
{
	const int e = WSAGetLastError();

	if (e == WSAEADDRINUSE || e == WSAEACCES)
		fprintf(stderr, "%s: the port is in use\n", what);
	else
		fprintf(stderr, "%s: Windows error %d\n", what, e);
}

/* Set the timeout of blocking calls. */
void net_timeout(int fd, int seconds)
{
	net_option(fd, SOL_SOCKET, SO_RCVTIMEO, seconds * 1000);
	net_option(fd, SOL_SOCKET, SO_SNDTIMEO, seconds * 1000);
}

/*
 * Send as much as possible without blocking. Windows has no flag for a single
 * call: the socket stays in non-blocking mode, see net_receive_all().
 */
int net_send_now(int fd, const void *data, size_t n)
{
	u_long on = 1;

	ioctlsocket(fd, FIONBIO, &on);
	return send(fd, data, n, 0);
}

/* Wait for exactly @n bytes. Return: false if the connection has ended. */
bool net_receive_all(int fd, void *data, size_t n)
{
	char *p = data;
	fd_set set;
	int got;

	while (n) {
		FD_ZERO(&set);
		FD_SET((SOCKET)fd, &set);
		if (select(0, &set, NULL, NULL, NULL) != 1)
			return false;
		got = recv(fd, p, n, 0);
		if (got < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
			continue;
		if (got <= 0)
			return false;
		p += got;
		n -= got;
	}
	return true;
}

#else

#include <sys/time.h>
#include <unistd.h>

bool net_start(void)
{
	/* A closed connection must not terminate the program. */
	signal(SIGPIPE, SIG_IGN);
	return true;
}

void net_close(int fd)
{
	close(fd);
}

void net_error(const char *what)
{
	perror(what);
}

void net_timeout(int fd, int seconds)
{
	const struct timeval t = { .tv_sec = seconds };

	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
}

int net_send_now(int fd, const void *data, size_t n)
{
	return send(fd, data, n, MSG_DONTWAIT);
}

bool net_receive_all(int fd, void *data, size_t n)
{
	return recv(fd, data, n, MSG_WAITALL) == (ssize_t)n;
}

#endif /* _WIN32 */

void net_option(int fd, int level, int name, int value)
{
	setsockopt(fd, level, name, (const void *)&value, sizeof(value));
}

/* Send, waits if necessary. Return: number of bytes, or -1. */
int net_send(int fd, const void *data, size_t n)
{
	return send(fd, data, n, 0);
}

/**
 * listen_on() - open a listening TCP socket
 * @port: port number
 * @everyone: bind to all addresses, not only to the loopback address
 * @backlog: maximum number of pending connections
 *
 * Return: the socket, or -1, see net_error().
 */
int listen_on(int port, bool everyone, int backlog)
{
	const struct sockaddr_in a = {
		.sin_family = AF_INET,
		.sin_port = htons(port),
		.sin_addr.s_addr =
			htonl(everyone ? INADDR_ANY : INADDR_LOOPBACK),
	};
	const int fd = socket(AF_INET, SOCK_STREAM, 0);

	if (fd < 0)
		return -1;
#ifdef _WIN32
	/* SO_REUSEADDR would permit two programs on the same port. */
	net_option(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
	net_option(fd, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
	if (bind(fd, (const struct sockaddr *)&a, sizeof(a)) ||
	    listen(fd, backlog)) {
		net_error("cannot open the port");
		net_close(fd);
		return -1;
	}
	return fd;
}
