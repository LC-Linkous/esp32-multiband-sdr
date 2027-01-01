// SPDX-License-Identifier: GPL-3.0-only
/*
 * Antenna switch of the Seeed XIAO ESP32-C6. Only part of the firmware for this
 * board, see CMakeLists.txt: on other boards, the pins can have another use.
 *
 * The switch is between the chip and both antennas. Its supply is off after a
 * reset, and it then blocks most of the signal.
 */
#include "driver/gpio.h"
#include "esp_rom_sys.h"

#include "antenna.h"

#define SWITCH_OFF GPIO_NUM_3 /* supply of the switch: 0 is on */
#define SWITCH_EXTERNAL GPIO_NUM_14 /* 0: ceramic antenna, 1: connector */

/* Call it before the receiver is calibrated. */
void antenna_init(void)
{
	const gpio_config_t pins = {
		.pin_bit_mask = BIT64(SWITCH_OFF) | BIT64(SWITCH_EXTERNAL),
		.mode = GPIO_MODE_OUTPUT,
	};

	/* The levels first, so that the pins start with them. */
	gpio_set_level(SWITCH_OFF, 0);
	gpio_set_level(SWITCH_EXTERNAL, ANTENNA_EXTERNAL);
	gpio_config(&pins);
	esp_rom_delay_us(1000);
}
