/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_attr.h"
#include "e32_nco_center.h"
#ifdef __cplusplus
extern "C" {
#endif
/* Continuous CB13 NCO backend. All full calibration occurs before READY. */
bool e32_tx_radio_prepare(uint32_t carrier_hz,uint8_t apwr);
/* SYNC PCM12 requires its fixed K9.5 centre. */
bool e32_tx_radio_prepare_shifted(uint32_t carrier_hz,uint8_t apwr,unsigned center_x2);
/* Key and stage fixed coarse words before the streaming runtime. */
bool e32_tx_radio_key(void);
typedef struct __attribute__((aligned(16))) {
    uint32_t fraction, primary, secondary;
} e32_nco_words_t;
/* Prepared DRAM table: only read during PCM12 RF loop; never modified by producer. */
const e32_nco_words_t *IRAM_ATTR e32_tx_radio_words(void);
void IRAM_ATTR e32_tx_radio_write_k(unsigned k);
void IRAM_ATTR e32_tx_radio_gate_off(void);
/* Vendor cleanup: call after leaving the streaming runtime. */
void e32_tx_radio_off(void);
void e32_tx_radio_release(void);
uint32_t e32_tx_radio_lo_hz(void);
void e32_tx_radio_power(uint16_t *rf,uint16_t *bb,uint16_t *attenuation);
#ifdef __cplusplus
}
#endif
