// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Commands from the host over the USB port of the chip.
 *
 * From ESP-SDR, https://github.com/ESPARGOS/esp-sdr, as changed by
 * https://github.com/LC-Linkous/yet-another-esp32-sdr, firmware/sdr-xw,
 * main/common/burst_serial.c and main/families/c5_c6_c61/receiver.c. Changed for
 * this project, January 2027: USB only, longer lines.
 *
 * The USB connection is left as the bootloader has set it up. It is not
 * interrupted, and the host can restart the chip, which esptool needs to flash
 * it without the buttons.
 */
#include <stdbool.h>
#include <stddef.h>
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/usb_serial_jtag_ll.h"

#include "lines.h"

#define LINE 1000 /* bytes, W is the longest command */
#define EXPIRES 3000000 /* us, an incomplete line is dropped then */

/*
 * Let the driver configure the USB unit, then remove it: interrupts are disabled
 * during capture, so the unit is accessed directly.
 */
esp_err_t lines_init(void)
{
	usb_serial_jtag_driver_config_t config = {
		.tx_buffer_size = 512,
		.rx_buffer_size = 512,
	};
	const esp_err_t err = usb_serial_jtag_driver_install(&config);

	return err ? err : usb_serial_jtag_driver_uninstall();
}

/* Wait for a command. Empty lines and those that are too long are ignored. */
const char *lines_read(void)
{
	static char line[LINE];
	static size_t used;
	static bool overflow;
	static int64_t last; /* time of the last byte, us */

	for (;;) {
		uint8_t c;

		if (usb_serial_jtag_ll_read_rxfifo(&c, 1) != 1) {
			vTaskDelay(1);
			continue;
		}
		if (esp_timer_get_time() - last > EXPIRES) {
			used = 0;
			overflow = false;
		}
		last = esp_timer_get_time();
		if (c == '\r')
			continue;
		if (c == '\n') {
			const bool valid = used && !overflow;

			line[used] = 0;
			used = 0;
			overflow = false;
			if (valid)
				return line;
		} else if (used < sizeof(line) - 1) {
			line[used++] = c;
		} else {
			overflow = true;
		}
	}
}
