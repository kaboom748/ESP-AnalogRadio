/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <stdbool.h>
// 75k / 39062.5 = 48/25. Power-of-two Q16 demand; round at Q10
// like the C5, with a fixed slope independent of the fractional clock.
#define C6_PDM_STEP 65536
#define C6_PDM_SLOPE 3934 // round((48/25)*65536*1024/(2047*16))
static inline __attribute__((always_inline)) int32_t c6_pdm_target(int16_t mpx) {
    return ((int32_t)mpx*C6_PDM_SLOPE+512)>>10;
}
static inline __attribute__((always_inline)) unsigned c6_pdm_base(int32_t target,unsigned center) {
    return (unsigned)((int32_t)center+(target>>16));
}
static inline __attribute__((always_inline)) uint32_t c6_pdm_demand(int32_t target) {
    return (uint32_t)target&65535u;
}
static inline __attribute__((always_inline)) bool c6_pdm_cell(int32_t *debt,uint32_t demand) {
    int32_t e=*debt+(int32_t)demand;
    bool high=e>=C6_PDM_STEP/2;
    if(high)e-=C6_PDM_STEP;
    *debt=e;return high;
}
// 160 MHz/(120k*10)=133+1/3 cycles. 30 cells = exactly 4000 cycles.
static inline __attribute__((always_inline)) uint32_t c6_pdm_period(unsigned *fraction){
    if(++*fraction==3u){*fraction=0;return 134u;}
    return 133u;
}
// Account for the actual *scheduled* 133/134-cycle widths. This prevents
// a repeating fractional-clock pattern from biasing the average frequency.
static inline __attribute__((always_inline)) bool c6_pdm_weighted_cell(int32_t *debt,uint32_t demand,uint32_t period){
    int32_t e=*debt+(int32_t)demand*(int32_t)period;
    const bool high=e>=((int32_t)period<<15);
    if(high)e-=(int32_t)period<<16;
    *debt=e;return high;
}
