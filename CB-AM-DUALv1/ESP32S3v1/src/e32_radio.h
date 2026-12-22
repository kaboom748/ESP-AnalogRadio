/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_attr.h"
#ifndef CB13_BENCH_IQ
#define CB13_BENCH_IQ 0
#endif
#if CB13_BENCH_IQ != 0 && CB13_BENCH_IQ != 1
#error "CB13_BENCH_IQ must be 0 or 1"
#endif
#ifdef __cplusplus
extern "C" {
#endif

esp_err_t e32_radio_init(void);
/* The S3 PHY accepts integer kHz. The getter returns the rounded LO in Hz. */
esp_err_t e32_radio_tune(uint32_t carrier_hz);
esp_err_t e32_radio_set_frequency_only(uint32_t carrier_hz);
uint32_t e32_radio_frequency_hz(void);
esp_err_t e32_radio_receive(uint32_t carrier_hz, int32_t fine_hz);
void e32_radio_idle(void);

/* A negative index selects the IQ-driven gain loop on the next RX start. */
void e32_radio_set_rx_gain(int index);
bool IRAM_ATTR e32_radio_rx_gain_automatic(void);
unsigned IRAM_ATTR e32_radio_rx_gain_index(void);
unsigned IRAM_ATTR e32_radio_rx_gain_maximum(void);
/* Streaming caller owns the gain register and runs with interrupts masked. */
bool IRAM_ATTR e32_radio_rx_gain_update(unsigned index);

/* Internal S3 SDK adapter. Only call these from cold paths in e32_radio.c. */
void e32_s3_select_channel(uint16_t reference_mhz);
void e32_s3_set_pll(uint32_t khz);
void e32_s3_rx_enable(void);
void e32_s3_hold_gain(unsigned index);
void e32_s3_phy_idle(void);

#if CB13_BENCH_IQ
typedef struct {
    uint32_t lo_control,filter_i,filter_q,calibration_flags;
} e32_radio_bench_readback_t;
/* Classic-only bench queries report unavailable on S3. */
bool e32_radio_bench_gain_code(unsigned index, uint16_t *code);
esp_err_t e32_radio_bench_readback(e32_radio_bench_readback_t *readback);
void e32_radio_bench_reinitialize(bool enabled);
void e32_radio_bench_hardware_agc(bool enabled);
bool e32_radio_bench_if(unsigned hz);
#endif
#ifdef __cplusplus
}
#endif
