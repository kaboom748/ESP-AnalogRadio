/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_attr.h"
#include "c6_sync_nco.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Continuous CB13 NCO backend. All full calibration occurs before READY. */
bool c6_tx_radio_prepare(uint32_t carrier_hz,uint8_t apwr);
bool IRAM_ATTR c6_tx_radio_key(void);
/* Native C6 fine steps are 39062.5 Hz. K=8 is LO + 312500 Hz. */
#define C6_TX_NCO_CARRIER_CODE 8
void IRAM_ATTR c6_tx_radio_write_k(unsigned k);
/* Export the four calibrated common Fraction words K8..K11.
 * Call after keying, before entering the IRAM PDM10 timing loop. */
void IRAM_ATTR c6_tx_radio_copy_fractions(uint32_t out[C6_SYNC_CODE_COUNT]);
void IRAM_ATTR c6_tx_radio_off(void);
void c6_tx_radio_release(void);
uint32_t c6_tx_radio_lo_hz(void);
void c6_tx_radio_power(uint16_t *rf,uint16_t *bb,uint16_t *attenuation);
#ifdef __cplusplus
}
#endif
