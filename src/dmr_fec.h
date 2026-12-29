/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * DMR channel coding, ETSI TS 102 361-1, annex B.
 *
 * Arrays named bit, info and raw hold one bit per byte. The arrays bytes, block
 * and parity are packed.
 */
#ifndef _DMR_FEC_H
#define _DMR_FEC_H

#include <stdbool.h>
#include <stdint.h>

#define DMR_INFO 196 /* information bits per burst */
#define DMR_POINTS 49 /* trellis constellation points per burst */

int dmr_slot_type(const uint8_t *bit);
int dmr_emb(const uint8_t *bit);
bool dmr_bptc(const uint8_t *info, uint8_t *bytes);
bool dmr_embedded_lc(const uint8_t *raw, uint8_t *bytes);
int dmr_trellis(const float *symbol, uint8_t *bytes);
bool dmr_lc_ok(const uint8_t *bytes, uint8_t mask);
uint16_t dmr_crc16(const uint8_t *bytes, int n);
uint16_t dmr_crc9(const uint8_t *block, int n);
uint32_t dmr_crc32(const uint8_t *bytes, int n);

uint32_t bits_get(const uint8_t *bit, int n);
void bits_put(uint8_t *bit, uint32_t v, int n);

/* Encoders, used by the self-test. */
uint32_t dmr_slot_type_word(int color, int type);
uint32_t dmr_emb_word(int color, int lcss);
void dmr_bptc_encode(const uint8_t *bytes, uint8_t *info);
void dmr_embedded_lc_encode(const uint8_t *bytes, uint8_t *raw);
void dmr_trellis_encode(const uint8_t *bytes, uint8_t *info);
void dmr_lc_parity(const uint8_t *bytes, uint8_t *parity);

#endif /* _DMR_FEC_H */
