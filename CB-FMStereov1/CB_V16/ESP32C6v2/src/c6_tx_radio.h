/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_attr.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Continuous CB13 NCO backend. All full calibration occurs before READY. */
bool c6_tx_radio_prepare(uint32_t carrier_hz,uint8_t apwr,unsigned center_k);
bool IRAM_ATTR c6_tx_radio_key(void);
/* Native C6 fine steps are 39062.5 Hz. K=8 is LO + 312500 Hz. */
#define C6_TX_NCO_STEP_HZ_X2 78125u
#define C6_TX_NCO_CARRIER_CODE 8
#define C6_TX_NCO_IN_GROUP_CENTER_CODE 9
void IRAM_ATTR c6_tx_radio_write_k(unsigned k);
/* Export the original calibrated words and coarse-write state for the
 * IRAM PDM10 engine. Call after keying, before entering its timing loop. */
typedef struct {uint32_t fraction,primary,secondary;} c6_tx_nco_words_t;
unsigned IRAM_ATTR c6_tx_radio_copy_codes(c6_tx_nco_words_t *out);
void IRAM_ATTR c6_tx_radio_off(void);
void c6_tx_radio_release(void);
uint32_t c6_tx_radio_lo_hz(void);
void c6_tx_radio_power(uint16_t *rf,uint16_t *bb,uint16_t *attenuation);
#ifdef __cplusplus
}
#endif
