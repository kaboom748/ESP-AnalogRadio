/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "esp_attr.h"
#include "esp_err.h"
#ifndef CB13_BENCH_IQ
#define CB13_BENCH_IQ 0
#endif
#ifdef __cplusplus
extern "C" {
#endif

#if CB13_BENCH_IQ
#define E32_ADC_BENCH_MAX_SAMPLES 16380u
typedef struct {
    const uint32_t *raw; /* NULL if no raw ADC dump is available. */
    uint32_t samples, capture_cycles, control, status;
    uint32_t saved_owner, saved_lane, saved_control;
    uint32_t restored; /* bits0/1/2/3: owner/lane/control/ADC force restored */
    uint32_t bad_index; /* UINT32_MAX unless the sentinel check failed. */
    int32_t native_i, native_q; /* Unshifted native signed Q6 accumulations. */
    uint32_t native_power, native_ready, trigger_delta_cycles;
    uint32_t native_done_at_raw_end; /* Qualifies equal-time-window comparisons. */
} e32_adc_bench_stats_t;

/* Preserve the bench UART contract. RAWADC requires a separate SRAM
 * reservation and is unavailable on this S3 build. The IQ and TIMING
 * commands use the hardware estimator and are independent of RAWADC. */
esp_err_t IRAM_ATTR e32_adc_bench_capture(unsigned n, e32_adc_bench_stats_t *stats);
#endif

#ifdef __cplusplus
}
#endif
