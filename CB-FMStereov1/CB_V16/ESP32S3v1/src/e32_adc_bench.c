/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "e32_adc_bench.h"

#if CB13_BENCH_IQ
/* The Classic dump aperture aliases a different address space on S3.
 * Never assign MAC ownership of memory used by an Arduino heap or stack.
 * Live I/Q uses the S3 FE estimator, without a MAC SRAM dump. */
esp_err_t e32_adc_bench_capture(unsigned n, e32_adc_bench_stats_t *stats)
{
    if (!stats) return ESP_ERR_INVALID_ARG;
    *stats = (e32_adc_bench_stats_t){ .bad_index = UINT32_MAX };
    if (n < 256u || n > E32_ADC_BENCH_MAX_SAMPLES) return ESP_ERR_INVALID_ARG;
    return ESP_ERR_NOT_SUPPORTED;
}
#endif
