/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * State of the board, and how far its start has come.
 *
 * From https://github.com/LC-Linkous/yet-another-esp32-sdr, firmware/sdr-xw,
 * main/common/xw_health.h. Copyright (C) 2026 LC Linkous. Changed for this
 * project, January 2027: steps of the start, no label.
 */
#ifndef _HEALTH_H
#define _HEALTH_H

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

/* Steps of the start. A failure is reported with the name of the step. */
enum step {
	STEP_MEMORY,
	STEP_SETTINGS,
	STEP_WIFI,
	STEP_RADIO,
	STEP_DONE,
	STEPS
};

extern unsigned long health_sent; /* frames of samples queued */
extern unsigned long health_failed; /* replies that the host did not read */

bool health_start(void);
void health_step(enum step step);
void health_error(esp_err_t err);
void health_done(void);
bool health_ready(void);
void health_line(char *out, size_t size);

#endif /* _HEALTH_H */
