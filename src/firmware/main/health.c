// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * State of the board, and how far its start has come.
 *
 * From https://github.com/LC-Linkous/yet-another-esp32-sdr, firmware/sdr-xw,
 * main/common/xw_health.c. Copyright (C) 2026 LC Linkous. Changed for this
 * project, January 2027: steps of the start, no label.
 *
 * The start of the receiver can fail or crash. Without the code below, the board
 * would restart again and again, and the host would only see that it does not
 * answer. Instead, the board connects without a receiver and reports the step.
 */
#include <inttypes.h>
#include <stdio.h>
#include "driver/temperature_sensor.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "hal/wdt_hal.h"

#include "health.h"

#define HEALTH_VERSION 1 /* of the format, as in yet-another-esp32-sdr */
#define MARK 0x53544550 /* "STEP": @at is valid */

static const char *const step_names[STEPS] = {
	[STEP_MEMORY] = "memory",
	[STEP_SETTINGS] = "settings in flash",
	[STEP_WIFI] = "Wi-Fi driver",
	[STEP_RADIO] = "radio",
	[STEP_DONE] = "after the start",
};

/* Not cleared by a restart, only without power. */
static RTC_NOINIT_ATTR uint32_t mark;
static RTC_NOINIT_ATTR uint32_t at;

static char problem[80]; /* empty: none */
static bool ready;

unsigned long health_sent;
unsigned long health_failed;

static const char *reset_name(esp_reset_reason_t reason)
{
	switch (reason) {
	case ESP_RST_POWERON:
		return "power-on";
	case ESP_RST_EXT:
		return "reset-pin";
	case ESP_RST_SW:
		return "software";
	case ESP_RST_PANIC:
		return "crash";
	case ESP_RST_INT_WDT:
		return "interrupt-watchdog";
	case ESP_RST_TASK_WDT:
		return "task-watchdog";
	case ESP_RST_WDT:
		return "watchdog";
	case ESP_RST_DEEPSLEEP:
		return "deep-sleep";
	case ESP_RST_BROWNOUT:
		return "brownout";
	case ESP_RST_SDIO:
		return "sdio";
	case ESP_RST_USB:
		return "usb";
	case ESP_RST_JTAG:
		return "jtag";
	case ESP_RST_EFUSE:
		return "efuse";
	case ESP_RST_PWR_GLITCH:
		return "power-glitch";
	case ESP_RST_CPU_LOCKUP:
		return "cpu-lockup";
	default:
		return "unknown";
	}
}

/**
 * health_start() - check how the previous start ended
 *
 * The watchdog of the bootloader is still running, see sdkconfig.defaults. It
 * restarts the board if the start takes more than 9 s.
 *
 * Return: false if the previous start crashed or stopped. The receiver must not
 * be started then. Removing the power or pressing RESET permits a new attempt.
 */
bool health_start(void)
{
	const bool known = mark == MARK && at < STEPS;
	const uint32_t last = at;

	mark = MARK;
	at = STEP_MEMORY;
	switch (esp_reset_reason()) {
	case ESP_RST_PANIC:
	case ESP_RST_CPU_LOCKUP:
	case ESP_RST_BROWNOUT:
	case ESP_RST_PWR_GLITCH:
		/* A crash during reception is no reason to remain silent. */
		if (!known || last == STEP_DONE)
			return true;
		break;
	case ESP_RST_INT_WDT:
	case ESP_RST_TASK_WDT:
	case ESP_RST_WDT:
		/* No other watchdog is in use. */
		break;
	default:
		return true;
	}
	snprintf(problem, sizeof(problem), "%s during the start, step: %s",
		 reset_name(esp_reset_reason()),
		 known ? step_names[last] : "unknown");
	return false;
}

/* The start continues with this step. */
void health_step(enum step step)
{
	at = step;
}

/* The current step has failed. */
void health_error(esp_err_t err)
{
	snprintf(problem, sizeof(problem), "%s: %s", step_names[at],
		 esp_err_to_name(err));
}

/* The start has ended, with or without a receiver. Stops the watchdog. */
void health_done(void)
{
	wdt_hal_context_t watchdog = RWDT_HAL_CONTEXT_DEFAULT();

	wdt_hal_write_protect_disable(&watchdog);
	wdt_hal_disable(&watchdog);
	wdt_hal_write_protect_enable(&watchdog);
	ready = !problem[0];
	at = STEP_DONE;
}

/* Return: true if the receiver can be used. */
bool health_ready(void)
{
	return ready;
}

/* Temperature of the chip in 0.1 degrees Celsius. Return: false if unknown. */
static bool temperature(int *tenths)
{
	static temperature_sensor_handle_t sensor;
	static bool tried;
	float celsius;

	if (!tried) {
		const temperature_sensor_config_t config =
			TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);

		tried = true;
		if (temperature_sensor_install(&config, &sensor) != ESP_OK) {
			sensor = NULL;
		} else if (temperature_sensor_enable(sensor) != ESP_OK) {
			temperature_sensor_uninstall(sensor);
			sensor = NULL;
		}
	}
	if (!sensor || temperature_sensor_get_celsius(sensor, &celsius) != ESP_OK)
		return false;
	*tenths = (int)(celsius * 10 + (celsius < 0 ? -.5f : .5f));
	return true;
}

/**
 * health_line() - describe the board in one line of JSON
 * @out: destination
 * @size: capacity of @out
 *
 * The format is that of yet-another-esp32-sdr, and "receiver" in addition: "ok"
 * or the reason why it was not started.
 */
void health_line(char *out, size_t size)
{
	const esp_reset_reason_t reason = esp_reset_reason();
	char temp[16] = "null";
	int t;

	if (temperature(&t))
		snprintf(temp, sizeof(temp), "%s%d.%d", t < 0 ? "-" : "",
			 (t < 0 ? -t : t) / 10, (t < 0 ? -t : t) % 10);
	snprintf(out, size,
		 "XW_HEALTH {\"v\":%d,\"reset\":\"%s\",\"reset_code\":%d,"
		 "\"uptime_ms\":%" PRId64 ",\"temp_c\":%s,\"heap_free\":%u,"
		 "\"heap_min\":%u,\"captures_sent\":%lu,\"send_failures\":%lu,"
		 "\"label\":\"\",\"receiver\":\"%s\"}\n",
		 HEALTH_VERSION, reset_name(reason), (int)reason,
		 esp_timer_get_time() / 1000, temp,
		 (unsigned int)heap_caps_get_free_size(MALLOC_CAP_DEFAULT),
		 (unsigned int)heap_caps_get_minimum_free_size(
			 MALLOC_CAP_DEFAULT),
		 health_sent, health_failed, ready ? "ok" : problem);
}
