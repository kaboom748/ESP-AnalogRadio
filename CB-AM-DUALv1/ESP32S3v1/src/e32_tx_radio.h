/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_attr.h"
#include "e32_nco_center.h"
/* ESP32-S3 libphy.a, phy_reg.o, start_tx_tone_step. Both fine
 * controls share a 32-bit register. Never update them separately. */
#define E32_TX_FRACTION_REG 0x60006050u
#ifdef __cplusplus
extern "C" {
#endif
/* Tune and prepare the paired NCO words. Keep the TX clock off until key(). */
bool e32_tx_radio_prepare(uint32_t carrier_hz,uint8_t apwr);
/* SYNC PCM12 requires its fixed K9.5 centre. */
bool e32_tx_radio_prepare_shifted(uint32_t carrier_hz,uint8_t apwr,unsigned center_x2);
/* Key and stage fixed coarse words before the streaming runtime. */
bool e32_tx_radio_key(void);
bool s3_check_muted_path(void);
typedef struct __attribute__((aligned(16))) {
    uint32_t fraction, primary, secondary;
} e32_nco_words_t;
/* Prepared DRAM table: only read during PCM12 RF loop; never modified by producer. */
const e32_nco_words_t *IRAM_ATTR e32_tx_radio_words(void);
void IRAM_ATTR e32_tx_radio_write_k(unsigned k);
void IRAM_ATTR e32_tx_radio_gate_off(void);
/* The signed gain field is an attenuation, specified as a positive magnitude. */
uint16_t e32_tx_radio_attenuation(uint8_t apwr);
void e32_tx_radio_prime_am(void);
bool IRAM_ATTR e32_tx_radio_check_am(const e32_nco_words_t *last);
bool e32_tx_radio_release_checked(void);
/* Both fine fields latch together. Keep the two S3 ASK stores adjacent,
 * with no RMW or barrier between them. The gates stay enabled. */
static inline __attribute__((always_inline)) void e32_tx_radio_write_am(
    uint32_t fine,uint32_t primary,uint32_t secondary) {
    __asm__ volatile("memw\n\ts32i %0, %3, 16\n\ts32i %1, %3, 0\n\ts32i %2, %3, 4\n\tmemw"
        :: "a"(fine), "a"(primary), "a"(secondary), "a"(E32_TX_FRACTION_REG-16u) : "memory");
}
/* Vendor cleanup: call after leaving the streaming runtime. */
void e32_tx_radio_off(void);
void e32_tx_radio_release(void);
uint32_t e32_tx_radio_lo_hz(void);
void e32_tx_radio_power(uint16_t *rf,uint16_t *bb,uint16_t *attenuation);
#ifdef __cplusplus
}
#endif
