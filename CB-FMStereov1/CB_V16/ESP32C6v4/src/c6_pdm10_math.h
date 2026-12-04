/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "c6_sync_nco.h"
// Same Q16 demand and weighted PDM10 as V20. The full-scale target is
// 1.5 steps (25/32 of 75 kHz), centred at K9.5. A Q11 slope of 6147
// maps +/-32752 to exactly +/-98304 Q16 units with one multiply/shift.
#define C6_PDM_STEP 65536
#define C6_PDM_SLOPE 6147
static inline __attribute__((always_inline)) int32_t c6_pdm_target(int16_t mpx) {
    return ((int32_t)mpx*C6_PDM_SLOPE+1024)>>11;
}
static inline __attribute__((always_inline)) void c6_pdm_sync_plan(int32_t target,unsigned *base,uint32_t *demand) {
    int32_t position=target+3*C6_PDM_STEP/2;
    if(position<0)position=0;
    if(position>3*C6_PDM_STEP)position=3*C6_PDM_STEP;
    unsigned offset=(uint32_t)position>>16;
    // K11 exact = all-high of K10/K11. Never plan K11/K12.
    if(offset==3u)offset=2u;
    *base=C6_SYNC_MIN_K+offset;
    *demand=(uint32_t)position-(offset<<16);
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
