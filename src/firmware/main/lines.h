/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Commands from the host over the USB port of the chip.
 *
 * From ESP-SDR, https://github.com/ESPARGOS/esp-sdr, as changed by
 * https://github.com/LC-Linkous/yet-another-esp32-sdr, firmware/sdr-xw,
 * main/common/burst_serial.h. Changed for this project, January 2027: USB only,
 * longer lines.
 */
#ifndef _LINES_H
#define _LINES_H

#include "esp_err.h"

esp_err_t lines_init(void);
const char *lines_read(void);

#endif /* _LINES_H */
