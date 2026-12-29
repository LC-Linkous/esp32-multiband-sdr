/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Server for the rtl_tcp protocol, for gqrx, SDR++ and other SDR programs.
 */
#ifndef _RTL_TCP_H
#define _RTL_TCP_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* A client is connected. Audio output is muted meanwhile. */
extern atomic_bool rtl_connected;

void rtl_start(int port, bool everyone);
void rtl_feed(const int16_t iq[][2], int n, double off, bool silent);

#endif /* _RTL_TCP_H */
