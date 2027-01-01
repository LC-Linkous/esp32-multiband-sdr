// SPDX-License-Identifier: GPL-3.0-only
/*
 * Antenna switch of the Seeed XIAO ESP32-C6, between the chip and its two
 * antennas. Its supply is off after a reset, and it then blocks most of the
 * signal.
 *
 * On other boards, the two pins can have another use. They are not driven unless
 * the board is recognized, or the host asks for it.
 */
#include "driver/gpio.h"
#include "esp_rom_sys.h"

#include "antenna.h"
#include "protocol.h"

#define SWITCH_OFF GPIO_NUM_3 /* supply of the switch: 0 is on */
#define SWITCH_CONNECTOR GPIO_NUM_14 /* 0: ceramic antenna, 1: connector */

static bool found;

static void set_input(gpio_num_t pin, bool up, bool down)
{
	const gpio_config_t c = {
		.pin_bit_mask = BIT64(pin),
		.mode = up || down ? GPIO_MODE_INPUT : GPIO_MODE_DISABLE,
		.pull_up_en = up,
		.pull_down_en = down,
	};

	gpio_config(&c);
}

/*
 * The XIAO has a pull-up of 10 kOhm at one pin and a pull-down of 5.1 kOhm at
 * the other one, according to its schematic (R21, R24). The resistors of the
 * chip, approx. 45 kOhm, are too weak to change these levels, but determine
 * those of an open pin.
 */
static bool is_xiao(void)
{
	bool yes;

	set_input(SWITCH_OFF, false, true);
	set_input(SWITCH_CONNECTOR, true, false);
	esp_rom_delay_us(1000);
	yes = gpio_get_level(SWITCH_OFF) && !gpio_get_level(SWITCH_CONNECTOR);
	set_input(SWITCH_OFF, false, false);
	set_input(SWITCH_CONNECTOR, false, false);
	return yes;
}

/**
 * antenna_select() - use one of the antennas
 * @which: ANTENNA_...
 */
void antenna_select(int which)
{
	const gpio_config_t pins = {
		.pin_bit_mask = BIT64(SWITCH_OFF) | BIT64(SWITCH_CONNECTOR),
		.mode = GPIO_MODE_OUTPUT,
	};

	/* The levels first, so that the pins start with them. */
	gpio_set_level(SWITCH_OFF, which == ANTENNA_OFF);
	gpio_set_level(SWITCH_CONNECTOR, which == ANTENNA_CONNECTOR);
	gpio_config(&pins);
	esp_rom_delay_us(1000);
}

/* Call it before the receiver is calibrated. */
void antenna_init(void)
{
	found = is_xiao();
	if (found)
		antenna_select(ANTENNA_ONBOARD);
}

/* Return: true if this board has the switch. */
bool antenna_found(void)
{
	return found;
}
