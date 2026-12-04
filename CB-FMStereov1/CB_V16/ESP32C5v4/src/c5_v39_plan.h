/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
// Same MPX area scaling and pure PDM algorithm as V38, parameterized for 8/16.
#define V39_STEP 1024000
#define V39_SLOPE ((int32_t)(((2000LL*512*2*75000*(1LL<<10))+(78125LL*32752)/2)/(78125LL*32752)))
static inline __attribute__((always_inline)) uint32_t v39_plan(int16_t sample,int32_t *debt,unsigned cells) {
    int32_t target=((int32_t)sample*V39_SLOPE+512)>>10;
    if(target < -2*V39_STEP) target=-2*V39_STEP;
    if(target > 2*V39_STEP) target=2*V39_STEP;
    const int offset=target < -V39_STEP ? -2 : target < 0 ? -1 : target < V39_STEP ? 0 : 1;
    const int32_t demand=target-offset*V39_STEP;
    int32_t e=*debt; uint32_t mask=0;
    // Unrolled compile-time specializations. No division in the hot path.
    if(cells==16) {
#pragma GCC unroll 16
        for(unsigned i=0;i<16;++i){e+=demand;if(e>=V39_STEP/2){e-=V39_STEP;mask|=1u<<i;}}
    } else {
#pragma GCC unroll 8
        for(unsigned i=0;i<8;++i){e+=demand;if(e>=V39_STEP/2){e-=V39_STEP;mask|=1u<<i;}}
    }
    *debt=e;return mask|((uint32_t)(8+offset)<<16);
}
