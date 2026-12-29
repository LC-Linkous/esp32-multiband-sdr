// SPDX-License-Identifier: GPL-3.0-only
/*
 * Packet log, shared by all decoders.
 */
#include <stdio.h>
#include <string.h>

#include "packets.h"

struct packet_log packet_log;

/* Store the packet contents. @n: bytes, truncated to PACKET_BYTES. */
void packet_set_data(struct packet_entry *p, const uint8_t *data, int n)
{
	if (n > PACKET_BYTES)
		n = PACKET_BYTES;
	memcpy(p->data, data, n);
	p->bits = n * 8;
}

/**
 * packet_set_text() - store a received message
 * @p: the packet
 * @text: untrusted data
 * @n: number of bytes
 *
 * Control characters are replaced by spaces, invalid UTF-8 by question marks.
 * Trailing spaces are removed.
 */
void packet_set_text(struct packet_entry *p, const uint8_t *text, int n)
{
	int i, len, at = 0;

	for (i = 0; i < n; i += len) {
		len = utf8_valid(text + i, n - i);
		if (at + (len ? len : 1) >= PACKET_TEXT)
			break;
		if (!len) {
			p->text[at++] = '?';
			len = 1;
		} else if (len == 1 && (text[i] < 32 || text[i] == 127)) {
			p->text[at++] = ' ';
		} else {
			memcpy(p->text + at, text + i, len);
			at += len;
		}
	}
	while (at && p->text[at - 1] == ' ')
		at--;
	p->text[at] = 0;
}

/**
 * packet_set_utf16() - store a received message in UTF-16
 * @p: the packet
 * @text: untrusted data, two bytes per code unit
 * @chars: number of code units
 * @little: little endian
 */
void packet_set_utf16(struct packet_entry *p, const uint8_t *text, int chars,
		      bool little)
{
	uint8_t utf8[PACKET_TEXT];
	unsigned int c;
	int i, n = 0;

	for (i = 0; i < chars && n + 3 < PACKET_TEXT; i++) {
		c = text[2 * i + little] << 8 | text[2 * i + !little];
		if (c >= 0xd800 && c < 0xe000) {
			/* Surrogates are not supported. */
			utf8[n++] = '?';
		} else if (c < 0x80) {
			utf8[n++] = c;
		} else if (c < 0x800) {
			utf8[n++] = 0xc0 | c >> 6;
			utf8[n++] = 0x80 | (c & 63);
		} else {
			utf8[n++] = 0xe0 | c >> 12;
			utf8[n++] = 0x80 | (c >> 6 & 63);
			utf8[n++] = 0x80 | (c & 63);
		}
	}
	packet_set_text(p, utf8, n);
}

void packet_log_add(const struct packet_entry *p)
{
	packet_log.list[packet_log.n++ % PACKETS] = *p;
}

/* Packets as JSON for the web page, newest first, starting at number @from. */
void packet_log_json(const struct packet_log *log, unsigned int from,
		     struct text *out)
{
	const struct packet_entry *p;
	unsigned int i;
	int k;

	text_add(out, "{\"n\":%u,\"list\":[", log->n);
	for (i = 0; i < PACKETS && i + from < log->n; i++) {
		p = &log->list[(log->n - 1 - i) % PACKETS];
		text_add(out, "%s{\"at\":%.3f,\"khz\":%.2f", i ? "," : "",
			 p->at, p->khz);
		text_add(out, ",\"kind\":\"%s\",\"info\":\"%s\"", p->kind,
			 p->info);
		text_add(out, ",\"baud\":%d,\"dev\":%d,\"pre\":%d", p->baud,
			 p->dev, p->preamble);
		if (p->snr)
			text_add(out, ",\"snr\":%d", p->snr);
		text_add(out, ",\"text\":\"");
		text_add_quoted(out, p->text);
		text_add(out, "\"");
		if (p->has_place)
			text_add(out, ",\"lat\":%.5f,\"lon\":%.5f", p->lat,
				 p->lon);
		text_add(out, ",\"crc\":%d,\"bits\":%d,\"hex\":\"", p->crc,
			 p->bits);
		for (k = 0; k < (p->bits + 7) / 8; k++)
			text_add(out, "%02x", p->data[k]);
		text_add(out, "\"}");
	}
	text_add(out, "]}");
}
