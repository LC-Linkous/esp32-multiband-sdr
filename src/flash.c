// SPDX-License-Identifier: GPL-3.0-only
/*
 * Write the firmware to the board, without other tools.
 *
 * The ESP32-C6 has a bootloader in its ROM, which cannot be overwritten. It is
 * started through the control lines of the serial port. Protocol:
 * https://docs.espressif.com/projects/esptool/en/latest/esp32c6/advanced-topics/serial-protocol.html
 * The sequences on the control lines, the watchdog registers and the timeouts
 * are those of esptool v5.7.0, https://github.com/espressif/esptool.
 */
#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "board.h"
#include "flash.h"

#define CHIP 13 /* ESP32-C6, in the image and in the reply of the ROM */
#define CHIP_AT 12 /* offset in the image */
#define TABLE_AT 0x8000 /* partition table */
#define FLASH_SIZE (4 << 20) /* of the smallest board */
#define BLOCK 0x400 /* bytes per command, maximum of the ROM */

/* Commands */
#define FLASH_BEGIN 0x02
#define FLASH_DATA 0x03
#define SYNC 0x08
#define WRITE_REG 0x09
#define READ_REG 0x0a
#define SPI_SET_PARAMS 0x0b
#define SPI_ATTACH 0x0d
#define FLASH_MD5 0x13
#define SECURITY_INFO 0x14

/* Watchdogs. They keep running when the reset came over the USB of the chip. */
#define WDT_CONFIG 0x600b1c00
#define WDT_PROTECT 0x600b1c18
#define SWD_CONFIG 0x600b1c1c
#define SWD_PROTECT 0x600b1c20
#define WDT_KEY 0x50d83aa1
#define SWD_AUTO_FEED (1u << 18)

/* Security: secure boot, or secure download mode */
#define LOCKED (1 << 0 | 1 << 2)

static int fd = -1;
static uint8_t reply[300];
static int reply_len;

static uint32_t get32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
	int i;

	for (i = 0; i < 4; i++)
		p[i] = v >> (8 * i);
}

/*
 * MD5, RFC 1321: the ROM calculates it over the flash.
 */

static void md5_block(uint32_t h[4], const uint8_t *p)
{
	static const uint8_t turns[4][4] = {
		{ 7, 12, 17, 22 }, { 5, 9, 14, 20 }, { 4, 11, 16, 23 },
		{ 6, 10, 15, 21 }
	};
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3], f, k;
	int i, at, r;

	for (i = 0; i < 64; i++) {
		if (i < 16) {
			f = (b & c) | (~b & d);
			at = i;
		} else if (i < 32) {
			f = (d & b) | (~d & c);
			at = (5 * i + 1) % 16;
		} else if (i < 48) {
			f = b ^ c ^ d;
			at = (3 * i + 5) % 16;
		} else {
			f = c ^ (b | ~d);
			at = 7 * i % 16;
		}
		k = (uint32_t)(int64_t)floor(fabs(sin(i + 1)) * 4294967296.);
		f += a + k + get32(p + 4 * at);
		r = turns[i / 16][i % 4];
		a = d;
		d = c;
		c = b;
		b += f << r | f >> (32 - r);
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
}

/* @hex: 33 bytes */
static void md5(const uint8_t *data, size_t n, char *hex)
{
	uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
	uint8_t last[128] = { 0 };
	const size_t rest = n % 64, size = rest < 56 ? 64 : 128;
	size_t i;

	for (i = 0; i + 64 <= n; i += 64)
		md5_block(h, data + i);
	memcpy(last, data + i, rest);
	last[rest] = 0x80;
	put32(last + size - 8, (uint32_t)(n << 3));
	put32(last + size - 4, (uint32_t)((uint64_t)n >> 29));
	for (i = 0; i < size; i += 64)
		md5_block(h, last + i);
	for (i = 0; i < 16; i++)
		sprintf(hex + 2 * i, "%02x", h[i / 4] >> (8 * (i % 4)) & 255);
}

/*
 * Commands to the ROM, in frames as in SLIP, RFC 1055
 */

#define END 0xc0
#define ESC 0xdb
#define ESC_END 0xdc
#define ESC_ESC 0xdd

static uint8_t in_buf[1024];
static int in_at, in_n;

static int next_byte(double end)
{
	while (in_at == in_n) {
		in_at = 0;
		in_n = serial_read(fd, in_buf, sizeof(in_buf), 5);
		if (in_n < 0) {
			in_n = 0;
			usleep(5000); /* the port can be gone for a moment */
		}
		if (!in_n && (quit || seconds_now() > end))
			return -1;
	}
	return in_buf[in_at++];
}

static void drain(void)
{
	in_at = in_n = 0;
	while (serial_read(fd, in_buf, sizeof(in_buf), 20) > 0)
		;
}

/* Read a frame into @reply. Return: false if none arrives until @end. */
static bool read_frame(double end)
{
	bool inside = false;
	int c;

	reply_len = 0;
	while ((c = next_byte(end)) >= 0) {
		if (c == END) {
			if (inside && reply_len)
				return true;
			inside = true;
			continue;
		}
		if (!inside)
			continue; /* text of the chip at its start */
		if (c == ESC) {
			c = next_byte(end);
			c = c == ESC_END ? END : c == ESC_ESC ? ESC : c;
		}
		if (reply_len < (int)sizeof(reply))
			reply[reply_len++] = c;
	}
	return false;
}

/**
 * command() - send a command and wait for its reply
 * @op: the command
 * @data: its parameters
 * @n: bytes
 * @check: checksum of the data, FLASH_DATA only
 * @extra: bytes of data in the reply in front of the status
 * @seconds: timeout
 *
 * The data of the reply are at @reply + 8, the value is at @reply + 4.
 *
 * Return: false if there is no reply, or if it reports an error.
 */
static bool command(int op, const uint8_t *data, int n, uint8_t check,
		    int extra, double seconds)
{
	static uint8_t out[2 * (BLOCK + 40)];
	const double end = seconds_now() + seconds;
	uint8_t head[8] = { 0, op, n, n >> 8, check };
	int i, c, len = 0;

	out[len++] = END;
	for (i = 0; i < 8 + n; i++) {
		c = i < 8 ? head[i] : data[i - 8];
		if (c == END || c == ESC) {
			out[len++] = ESC;
			c = c == END ? ESC_END : ESC_ESC;
		}
		out[len++] = c;
	}
	out[len++] = END;
	if (!serial_write(fd, out, len))
		return false;
	while (read_frame(end)) {
		if (reply_len >= 10 && reply[0] == 1 && reply[1] == op)
			return reply_len >= 10 + extra && !reply[8 + extra];
	}
	return false;
}

static bool write_reg(uint32_t address, uint32_t value)
{
	uint8_t d[16] = { 0 };

	put32(d, address);
	put32(d + 4, value);
	put32(d + 8, 0xffffffff);
	return command(WRITE_REG, d, sizeof(d), 0, 0, 3);
}

/*
 * Connection
 */

static void lines(bool dtr, bool rts, int ms)
{
	serial_lines(fd, dtr, rts);
	usleep(ms * 1000);
}

/* Start the bootloader. @native: over the USB port of the chip itself. */
static void enter_bootloader(bool native)
{
	if (native) {
		lines(false, false, 100);
		lines(true, false, 100);
		/* Not through (0, 0), which would end the reset. */
		lines(true, true, 0);
		lines(false, true, 100);
		lines(false, false, 50);
	} else {
		lines(false, false, 0);
		lines(true, true, 0);
		lines(false, true, 100);
		lines(true, false, 50);
		lines(false, false, 50);
	}
}

static bool synchronize(void)
{
	uint8_t d[36] = { 7, 7, 0x12, 0x20 };
	int i;

	memset(d + 4, 0x55, 32);
	for (i = 0; i < 5 && !quit; i++) {
		drain();
		if (command(SYNC, d, sizeof(d), 0, 0, .2)) {
			/* It answers several times. */
			while (read_frame(seconds_now() + .1))
				;
			return true;
		}
	}
	return false;
}

/* The port can disappear while the chip restarts. */
static bool reopen(const char *port)
{
	const double end = seconds_now() + 5;

	if (fd >= 0)
		serial_close(fd);
	do {
		fd = serial_open(port);
		if (fd >= 0)
			return true;
		usleep(200000);
	} while (!quit && seconds_now() < end);
	return false;
}

static bool connect_rom(const char *port, bool native)
{
	int tries;

	fd = serial_open(port);
	if (fd < 0)
		return false;
	for (tries = 0; tries < 4 && !quit; tries++) {
		/* The last one: started with the buttons of the board. */
		if (tries < 3) {
			enter_bootloader(tries == 1 ? !native : native);
			if (serial_read(fd, in_buf, 1, 5) < 0 && !reopen(port))
				return false;
		}
		if (synchronize())
			return true;
	}
	return false;
}

/* Is it the right chip, and may it be written? */
static bool check_chip(void)
{
	uint32_t flags, chip;

	if (!command(SECURITY_INFO, NULL, 0, 0, 20, 3)) {
		puts("The chip does not say what it is. Is it an ESP32-C6?");
		return false;
	}
	flags = get32(reply + 8);
	chip = get32(reply + 8 + 12);
	if (chip != CHIP) {
		printf("This is a different chip, number %u. The firmware is for the ESP32-C6 only.\n",
		       (unsigned int)chip);
		return false;
	}
	if (flags & LOCKED || __builtin_popcount(reply[8 + 4]) & 1) {
		puts("This chip is locked: secure boot or encryption is active. Nothing was changed.");
		return false;
	}
	return true;
}

static bool stop_watchdogs(void)
{
	uint8_t d[4];

	put32(d, SWD_CONFIG);
	return write_reg(WDT_PROTECT, WDT_KEY) && write_reg(WDT_CONFIG, 0) &&
	       write_reg(WDT_PROTECT, 0) && write_reg(SWD_PROTECT, WDT_KEY) &&
	       command(READ_REG, d, 4, 0, 0, 3) &&
	       write_reg(SWD_CONFIG, get32(reply + 4) | SWD_AUTO_FEED) &&
	       write_reg(SWD_PROTECT, 0);
}

/*
 * Writing
 */

static bool prepare_flash(size_t size)
{
	uint8_t attach[8] = { 0 }, params[24], begin[20];

	put32(params, 0);
	put32(params + 4, FLASH_SIZE);
	put32(params + 8, 64 * 1024);
	put32(params + 12, 4 * 1024);
	put32(params + 16, 256);
	put32(params + 20, 0xffff);
	put32(begin, size);
	put32(begin + 4, (size + BLOCK - 1) / BLOCK);
	put32(begin + 8, BLOCK);
	put32(begin + 12, 0); /* address */
	put32(begin + 16, 0); /* not encrypted */
	printf("Erasing...");
	fflush(stdout);
	return command(SPI_ATTACH, attach, sizeof(attach), 0, 0, 3) &&
	       command(SPI_SET_PARAMS, params, sizeof(params), 0, 0, 3) &&
	       command(FLASH_BEGIN, begin, sizeof(begin), 0, 0, 60);
}

static bool write_block(const uint8_t *data, size_t n, int number)
{
	uint8_t d[16 + BLOCK], check = 0xef;
	int i, tries;

	put32(d, BLOCK);
	put32(d + 4, number);
	put32(d + 8, 0);
	put32(d + 12, 0);
	memset(d + 16, 0xff, BLOCK);
	memcpy(d + 16, data, n);
	for (i = 0; i < BLOCK; i++)
		check ^= d[16 + i];
	for (tries = 0; tries < 3 && !quit; tries++) {
		if (command(FLASH_DATA, d, sizeof(d), check, 0, 3))
			return true;
	}
	return false;
}

static bool write_image(const uint8_t *image, size_t size)
{
	size_t at;
	int percent = -1, now;

	for (at = 0; at < size; at += BLOCK) {
		if (!write_block(image + at, size - at < BLOCK ? size - at : BLOCK,
				 at / BLOCK))
			return false;
		now = (at + BLOCK) * 100 / size;
		if (now > 100)
			now = 100;
		if (now != percent)
			printf("\rWriting: %d%%   ", now);
		percent = now;
		fflush(stdout);
	}
	puts("");
	return true;
}

static bool verify(const uint8_t *image, size_t size)
{
	uint8_t d[16] = { 0 };
	char want[33];

	md5(image, size, want);
	put32(d + 4, size);
	return command(FLASH_MD5, d, sizeof(d), 0, 32, 60) &&
	       !memcmp(reply + 8, want, 32);
}

/*
 * The file
 */

static bool ends_with(const char *s, const char *end)
{
	const size_t n = strlen(s), m = strlen(end);

	return n >= m && !strcmp(s + n - m, end);
}

#define PREFIX "esp32-multiband-sdr-esp32c6-"

/* Compare names with version numbers: v0.10.0 is newer than v0.9.0. */
static int compare_versions(const char *a, const char *b)
{
	long x, y;
	char *end;

	while (*a && *b) {
		if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
			x = strtol(a, &end, 10);
			a = end;
			y = strtol(b, &end, 10);
			b = end;
			if (x != y)
				return x < y ? -1 : 1;
		} else if (*a != *b) {
			return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
		} else {
			a++;
			b++;
		}
	}
	return !*b - !*a;
}

/* Find the newest firmware in @dir. @best: its name and path so far. */
static void search_dir(const char *dir, char *best, char *path, size_t size)
{
	struct dirent *e;
	DIR *d = opendir(dir);

	while (d && (e = readdir(d))) {
		if (strncmp(e->d_name, PREFIX, strlen(PREFIX)) ||
		    !ends_with(e->d_name, ".bin") || strlen(e->d_name) > 99 ||
		    compare_versions(e->d_name, best) <= 0)
			continue;
		strcpy(best, e->d_name);
		snprintf(path, size, "%s/%s", dir, e->d_name);
	}
	if (d)
		closedir(d);
}

/* Next to the program, or in the backups of the repository. */
static bool find_file(const char *program_dir, char *path, size_t size)
{
	char all[1200], dir[1500], best[100] = "";
	struct dirent *e;
	DIR *d;

	search_dir(program_dir, best, path, size);
	if (*best)
		return true;
	snprintf(all, sizeof(all), "%s/firmware/bin", program_dir);
	d = opendir(all);
	while (d && (e = readdir(d))) {
		if (e->d_name[0] != 'v')
			continue;
		snprintf(dir, sizeof(dir), "%s/%s", all, e->d_name);
		search_dir(dir, best, path, size);
	}
	if (d)
		closedir(d);
	return *best;
}

/* Return: the content, NULL if it is not a complete firmware for this chip. */
static const uint8_t *load(const char *path, size_t *size)
{
	static uint8_t data[FLASH_SIZE + 1];
	FILE *f = fopen(path, "rb");

	if (!f) {
		perror(path);
		return NULL;
	}
	*size = fread(data, 1, sizeof(data), f);
	fclose(f);
	if (*size > TABLE_AT + 32 && *size <= FLASH_SIZE && data[0] == 0xe9 &&
	    data[CHIP_AT] == CHIP && !data[CHIP_AT + 1] &&
	    data[TABLE_AT] == 0xaa && data[TABLE_AT + 1] == 0x50)
		return data;
	printf("%s\nis not a complete firmware for the ESP32-C6. Nothing was changed.\n",
	       path);
	return NULL;
}

/*
 * The port
 */

static int ask_port(const struct serial_port *list, int n)
{
	char line[20];
	int i, v;

	puts("Several ports. Which one is the board?");
	for (i = 0; i < n; i++)
		printf("  %d) %s%s%s\n", i + 1, list[i].path,
		       *list[i].id ? "   ID " : "", list[i].id);
	printf("Number: ");
	fflush(stdout);
	v = fgets(line, sizeof(line), stdin) ? atoi(line) : 0;
	return v >= 1 && v <= n ? v - 1 : -1;
}

/* @native: set if it is the USB port of the chip itself. */
static bool choose_port(char *port, bool *native)
{
	struct serial_port list[PORTS_MAX];
	int i, n;

	n = serial_list(NULL, list, PORTS_MAX);
	if (board.search) {
		*native = false;
		for (i = 0; i < n; i++)
			*native |= !strcmp(list[i].path, board.search);
		n = serial_list(board.search, list, PORTS_MAX);
	} else {
		*native = n;
		if (!n)
			n = serial_list_other(list, PORTS_MAX);
	}
	if (!n) {
		puts("No port found. Is the board plugged in, with a cable that carries data?");
		return false;
	}
	i = n > 1 ? ask_port(list, n) : 0;
	if (i < 0) {
		puts("Not a number of the list.");
		return false;
	}
	memcpy(port, list[i].path, SERIAL_PATH);
	return true;
}

/* Restart the chip and connect to the new firmware. */
static void start_firmware(const char *port, bool native)
{
	const double end = seconds_now() + 8;

	lines(false, true, 200);
	lines(false, false, 200);
	serial_close(fd);
	fd = -1;
	if (!native && board.search) {
		puts("Done. Connect the port marked USB for receiving.");
		return;
	}
	board.search = port;
	usleep(1000000);
	while (!quit && seconds_now() < end) {
		if (board_find(NULL, 2440000, -1)) {
			board_stop();
			board_close();
			printf("Done. The board runs the firmware %s.\n",
			       board.build);
			return;
		}
		usleep(500000);
	}
	puts("Done, the firmware is on the board. Now unplug it and plug it in again.");
}

static int give_up(const char *why)
{
	printf("\n%s\n", why);
	if (fd >= 0)
		serial_close(fd);
	return 1;
}

/**
 * flash() - write the firmware to the board
 * @file: firmware, NULL: the newest one of this program
 * @program_dir: folder of the program
 *
 * Return: exit code of the program.
 */
int flash(const char *file, const char *program_dir)
{
	static char path[1700], port[SERIAL_PATH];
	bool native;
	const uint8_t *image;
	size_t size;

	if (file) {
		snprintf(path, sizeof(path), "%s", file);
	} else if (!find_file(program_dir, path, sizeof(path))) {
		printf("No firmware found in %s. Give the file: flash FILE.bin\n",
		       program_dir);
		return 1;
	}
	image = load(path, &size);
	if (!image || !choose_port(port, &native))
		return 1;
	printf("Firmware: %s\nBoard:    %s\n"
	       "This replaces what is on the board. Do not unplug it.\n",
	       path, port);
	if (!connect_rom(port, native))
		return give_up("The board does not answer. Close other programs that use it. If this does not help:\n"
			       "hold BOOT, press RESET, release BOOT, then try again. On the XIAO, they are marked B\n"
			       "and R. Nothing was changed.");
	if (!check_chip() || !stop_watchdogs())
		return give_up("Nothing was changed.");
	if (!prepare_flash(size) || !write_image(image, size))
		return give_up("Writing failed. The firmware is incomplete: try again. The board cannot be damaged by\n"
			       "this, its bootloader stays.");
	if (!verify(image, size))
		return give_up("The content of the board differs from the file. Try again.");
	puts("Verified: the board has the same content as the file.");
	start_firmware(port, native);
	return 0;
}
