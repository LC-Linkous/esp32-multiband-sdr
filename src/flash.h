/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Write the firmware to the board, without other tools.
 */
#ifndef _FLASH_H
#define _FLASH_H

int flash(const char *file, const char *program_dir);

#endif /* _FLASH_H */
