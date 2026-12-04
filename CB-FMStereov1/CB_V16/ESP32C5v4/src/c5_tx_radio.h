/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_attr.h"
#include "../c5_lp_protocol.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Continuous CB13 NCO backend. All full calibration occurs before READY. */
bool c5_tx_radio_prepare(uint64_t carrier_hz,uint8_t apwr);
bool c5_tx_radio_prepare_shifted(uint64_t carrier_hz,uint8_t apwr,unsigned center_x2);
bool IRAM_ATTR c5_tx_radio_key(void);
/* Native C5 fine steps are 39062.5 Hz. K=8 is LO + 312500 Hz. */
#define C5_TX_NCO_STEP_HZ_X2 78125u
#define C5_TX_NCO_CARRIER_CODE 8
void IRAM_ATTR c5_tx_radio_write_k(unsigned k);
void c5_tx_radio_copy_codes(c5_lp_code_t *dest, unsigned capacity);
void IRAM_ATTR c5_tx_radio_off(void);
void c5_tx_radio_release(void);
uint64_t c5_tx_radio_lo_hz(void);
/* Diagnostics for 5 GHz TX calibration/bench verification. */
const char *c5_tx_radio_last_error(void);
bool c5_tx_radio_is_5g(void);
unsigned c5_tx_radio_table_index(void);
void c5_tx_radio_power(uint16_t *rf,uint16_t *bb,uint16_t *attenuation);
#ifdef __cplusplus
}
#endif
