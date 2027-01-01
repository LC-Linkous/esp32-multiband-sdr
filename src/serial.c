// SPDX-License-Identifier: GPL-3.0-only
/*
 * Access to the USB serial port, for macOS, Linux and Windows.
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "serial.h"

/* Print why a port cannot be opened, once: the search is repeated. */
static void complain(const char *path, const char *why)
{
	static char last[2 * SERIAL_PATH];
	char now[sizeof(last)];

	snprintf(now, sizeof(now), "%s: %s", path, why);
	if (!strcmp(now, last))
		return;
	strcpy(last, now);
	fprintf(stderr, "%s\n", now);
}

/* Accept a serial number of letters, digits and colons only, otherwise "". */
static void take_id(char *to, size_t size, const char *from)
{
	size_t n = strcspn(from, "\r\n");
	size_t i;

	for (i = 0; i < n; i++) {
		if (!isalnum((unsigned char)from[i]) && from[i] != ':')
			n = 0;
	}
	snprintf(to, size, "%.*s", (int)(n < size ? n : 0), from);
}

#ifdef _WIN32

#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>

/* USB Serial/JTAG unit of the ESP32 series, the native USB port. */
#define BOARD_ID "VID_303A&PID_1001"

#define BUFFER (1 << 16) /* bytes, requested from the driver */

static HANDLE port = INVALID_HANDLE_VALUE;
static int port_wait; /* ms, timeout in effect */

/*
 * A read returns as soon as there is data. Without data, it waits for @ms: this
 * combination of values is defined for that purpose.
 */
static bool set_wait(int ms)
{
	COMMTIMEOUTS t = {
		.ReadIntervalTimeout = MAXDWORD,
		.ReadTotalTimeoutMultiplier = MAXDWORD,
		.ReadTotalTimeoutConstant = ms,
		.WriteTotalTimeoutConstant = 1000,
	};

	if (ms == port_wait)
		return true;
	port_wait = ms;
	return SetCommTimeouts(port, &t);
}

/**
 * serial_open() - open a port for binary data
 * @path: device, on Windows COM and a number
 *
 * Return: descriptor for the other functions, or -1.
 */
int serial_open(const char *path)
{
	char name[SERIAL_PATH + 8];
	DCB d = { .DCBlength = sizeof(d) };

	/* The prefix is required from COM10 on. */
	snprintf(name, sizeof(name), "%s%s", *path == '\\' ? "" : "\\\\.\\",
		 path);
	port = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL,
			   OPEN_EXISTING, 0, NULL);
	if (port == INVALID_HANDLE_VALUE) {
		complain(path, GetLastError() == ERROR_ACCESS_DENIED ?
				       "in use by another program" :
				       "no such port");
		return -1;
	}
	port_wait = -1;
	SetupComm(port, BUFFER, BUFFER);
	if (!GetCommState(port, &d) || !set_wait(100)) {
		serial_close(0);
		return -1;
	}
	/* The baud rate has no effect on USB. No flow control, no conversion. */
	d.BaudRate = CBR_115200;
	d.ByteSize = 8;
	d.Parity = NOPARITY;
	d.StopBits = ONESTOPBIT;
	d.fBinary = TRUE;
	d.fParity = FALSE;
	d.fOutxCtsFlow = FALSE;
	d.fOutxDsrFlow = FALSE;
	d.fDsrSensitivity = FALSE;
	d.fOutX = FALSE;
	d.fInX = FALSE;
	d.fNull = FALSE;
	d.fErrorChar = FALSE;
	d.fAbortOnError = FALSE;
	/* Both on, as on the other systems: other states can reset a chip. */
	d.fDtrControl = DTR_CONTROL_ENABLE;
	d.fRtsControl = RTS_CONTROL_ENABLE;
	SetCommState(port, &d);
	PurgeComm(port, PURGE_RXCLEAR | PURGE_TXCLEAR);
	return 0;
}

void serial_close(int fd)
{
	(void)fd;
	if (port != INVALID_HANDLE_VALUE)
		CloseHandle(port);
	port = INVALID_HANDLE_VALUE;
}

/* Set the control lines, which can restart a chip. */
void serial_lines(int fd, bool dtr, bool rts)
{
	(void)fd;
	/* DTR first: some drivers send both only when RTS is set. */
	EscapeCommFunction(port, dtr ? SETDTR : CLRDTR);
	EscapeCommFunction(port, rts ? SETRTS : CLRRTS);
}

/* Return: true if all bytes were written. */
bool serial_write(int fd, const void *data, size_t n)
{
	DWORD done;

	return fd >= 0 && WriteFile(port, data, n, &done, NULL) && done == n;
}

/**
 * serial_read() - wait for data
 * @fd: port
 * @data: destination
 * @size: maximum number of bytes
 * @ms: timeout, ms
 *
 * Return: number of bytes, 0 on timeout, -1 on error.
 */
int serial_read(int fd, void *data, size_t size, int ms)
{
	DWORD n;

	if (fd < 0) {
		Sleep(ms);
		return 0;
	}
	if (!set_wait(ms) || !ReadFile(port, data, size, &n, NULL))
		return -1;
	return n;
}

/* Read the name of a port, for example COM5. */
static bool port_name(HDEVINFO all, SP_DEVINFO_DATA *dev, char *name)
{
	DWORD size = SERIAL_PATH - 1;
	HKEY key;
	bool ok;

	key = SetupDiOpenDevRegKey(all, dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV,
				   KEY_READ);
	if (key == INVALID_HANDLE_VALUE)
		return false;
	memset(name, 0, SERIAL_PATH);
	ok = !RegQueryValueExA(key, "PortName", NULL, NULL, (BYTE *)name,
			       &size);
	RegCloseKey(key);
	return ok && !strncmp(name, "COM", 3);
}

/*
 * Read the serial number. The port is one of two functions of the USB device,
 * which is its parent. Windows makes up a text with "&" if there is no number.
 */
static void port_id(DEVINST dev, char *id, size_t size)
{
	char name[MAX_DEVICE_ID_LEN];
	const char *last;
	DEVINST parent;

	*id = 0;
	if (CM_Get_Parent(&parent, dev, 0) != CR_SUCCESS ||
	    CM_Get_Device_IDA(parent, name, sizeof(name), 0) != CR_SUCCESS ||
	    !strstr(name, BOARD_ID))
		return;
	last = strrchr(name, '\\');
	if (last)
		take_id(id, size, last + 1);
}

/* @boards: ports of the ESP32 series itself, or all others */
static int list_ports(bool boards, struct serial_port *list, int max)
{
	SP_DEVINFO_DATA dev = { .cbSize = sizeof(dev) };
	char id[1024];
	HDEVINFO all;
	int i, n = 0;

	all = SetupDiGetClassDevsA(&GUID_DEVCLASS_PORTS, NULL, NULL,
				   DIGCF_PRESENT);
	if (all == INVALID_HANDLE_VALUE)
		return 0;
	for (i = 0; n < max && SetupDiEnumDeviceInfo(all, i, &dev); i++) {
		memset(id, 0, sizeof(id));
		if (SetupDiGetDeviceRegistryPropertyA(all, &dev,
						      SPDRP_HARDWAREID, NULL,
						      (BYTE *)id,
						      sizeof(id) - 2, NULL) &&
		    !strstr(id, BOARD_ID) != boards && port_name(all, &dev, list[n].path)) {
			port_id(dev.DevInst, list[n].id, sizeof(list[n].id));
			n++;
		}
	}
	SetupDiDestroyDeviceInfoList(all);
	return n;
}

/**
 * serial_list() - find the ports to try
 * @port: name given by the user, or NULL to search
 * @list: result
 * @max: capacity of @list
 *
 * Context: any thread.
 *
 * Return: number of ports.
 */
int serial_list(const char *port, struct serial_port *list, int max)
{
	if (port) {
		snprintf(list[0].path, SERIAL_PATH, "%s", port);
		list[0].id[0] = 0;
		return 1;
	}
	return list_ports(true, list, max);
}

/* All other ports, for example a separate USB chip on the board. */
int serial_list_other(struct serial_port *list, int max)
{
	return list_ports(false, list, max);
}

#else

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#ifdef __APPLE__
#define NO_ACCESS "no permission"
#else
#define NO_ACCESS                                                 \
	"no permission. Run: sudo usermod -aG dialout $USER, then " \
	"log out and in again"
#endif

int serial_open(const char *path)
{
	const int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	struct termios t;

	if (fd < 0) {
		complain(path, errno == EACCES ? NO_ACCESS : strerror(errno));
		return -1;
	}
	if (tcgetattr(fd, &t)) {
		complain(path, "not a serial port");
		close(fd);
		return -1;
	}
	cfmakeraw(&t);
	/* Without effect on the USB port of the chip. */
	cfsetspeed(&t, B115200);
	t.c_cflag |= CLOCAL | CREAD;
	/* Closing the port must not reset the board. */
	t.c_cflag &= ~HUPCL;
	tcsetattr(fd, TCSANOW, &t);
	tcflush(fd, TCIOFLUSH);
	return fd;
}

/*
 * macOS discards what has not been sent yet, for example the command that stops
 * the board. Wait for it, but not for long: the board can be gone.
 */
void serial_close(int fd)
{
	int i, waiting;

	for (i = 0; i < 20; i++) {
		if (ioctl(fd, TIOCOUTQ, &waiting) || waiting <= 0)
			break;
		usleep(10000);
	}
	close(fd);
}

/* Return: false if it takes more than 1 s, because nobody reads. */
bool serial_write(int fd, const void *data, size_t n)
{
	struct pollfd p = { .fd = fd, .events = POLLOUT };
	const char *b = data;
	ssize_t done;

	while (fd >= 0 && n) {
		done = write(fd, b, n);
		if (done < 0 && errno != EAGAIN && errno != EINTR)
			return false;
		if (done > 0) {
			b += done;
			n -= done;
		} else if (poll(&p, 1, 1000) <= 0) {
			return false;
		}
	}
	return !n;
}

/* Both at once: some boards restart in between otherwise. */
void serial_lines(int fd, bool dtr, bool rts)
{
	int now;

	if (ioctl(fd, TIOCMGET, &now))
		return;
	now &= ~(TIOCM_DTR | TIOCM_RTS);
	now |= (dtr ? TIOCM_DTR : 0) | (rts ? TIOCM_RTS : 0);
	ioctl(fd, TIOCMSET, &now);
}

int serial_read(int fd, void *data, size_t size, int ms)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	ssize_t n;

	if (poll(&p, 1, ms) <= 0)
		return 0;
	n = read(fd, data, size);
	return n > 0 ? n : -1;
}

/* USB Serial/JTAG unit of the ESP32 series, the native USB port. */
#define BOARD_VENDOR "303a"
#define BOARD_PRODUCT "1001"

#ifndef SYS_TTY
#define SYS_TTY "/sys/class/tty" /* Linux */
#endif

/* Read an ID of the USB device. Return: false if it is not available. */
static bool usb_id(const char *tty, const char *name, char *id, int size)
{
	char path[SERIAL_PATH + 64];
	FILE *f;
	bool ok;

	snprintf(path, sizeof(path), SYS_TTY "/%s/device/../%s", tty, name);
	f = fopen(path, "r");
	if (!f)
		return false;
	ok = fgets(id, size, f);
	fclose(f);
	return ok;
}

/* Return: false if this is known to be a different device. */
static bool may_be_board(const char *path)
{
	const char *tty = strrchr(path, '/') + 1;
	char vendor[5], product[5];

	if (!usb_id(tty, "idVendor", vendor, sizeof(vendor)) ||
	    !usb_id(tty, "idProduct", product, sizeof(product)))
		return true;
	return !strcmp(vendor, BOARD_VENDOR) &&
	       !strcmp(product, BOARD_PRODUCT);
}

/*
 * @port can be a glob pattern. NULL: all USB serial ports that may be a board.
 * macOS does not provide the USB ID in the file system.
 */
int serial_list(const char *port, struct serial_port *list, int max)
{
	char id[64];
	glob_t g = { 0 };
	size_t i;
	int n = 0;

	if (port) {
		glob(port, GLOB_NOCHECK, NULL, &g);
	} else {
		glob("/dev/cu.usbmodem*", 0, NULL, &g);
		glob("/dev/ttyACM*", g.gl_pathc ? GLOB_APPEND : 0, NULL, &g);
	}
	for (i = 0; n < max && i < g.gl_pathc; i++) {
		if (!port && !may_be_board(g.gl_pathv[i]))
			continue;
		snprintf(list[n].path, SERIAL_PATH, "%s", g.gl_pathv[i]);
		list[n].id[0] = 0;
		if (strchr(list[n].path, '/') &&
		    usb_id(strrchr(list[n].path, '/') + 1, "serial", id,
			   sizeof(id)))
			take_id(list[n].id, sizeof(list[n].id), id);
		n++;
	}
	globfree(&g);
	return n;
}

/* Ports of separate USB chips, which are on boards with two ports. */
int serial_list_other(struct serial_port *list, int max)
{
	static const char *const patterns[] = {
		"/dev/ttyUSB*", "/dev/ttyACM*", "/dev/cu.usbserial*",
		"/dev/cu.wchusbserial*", "/dev/cu.SLAB*"
	};
	glob_t g = { 0 };
	size_t i;
	int n = 0;

	for (i = 0; i < sizeof(patterns) / sizeof(*patterns); i++)
		glob(patterns[i], i ? GLOB_APPEND : 0, NULL, &g);
	for (i = 0; n < max && i < g.gl_pathc; i++) {
		snprintf(list[n].path, SERIAL_PATH, "%s", g.gl_pathv[i]);
		list[n++].id[0] = 0;
	}
	globfree(&g);
	return n;
}

#endif /* _WIN32 */
