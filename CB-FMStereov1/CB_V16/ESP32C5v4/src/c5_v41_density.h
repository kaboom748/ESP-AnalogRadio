/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "c5_v39_plan.h"
#include <stdbool.h>
// One 32-bit command per 120 kHz MPX sample: bits 23:20 base NCO,
// bits 19:0 exact area demand. LP never computes a PDM bit.
#define V41_DEMAND_BITS 20u
#define V41_DEMAND_MASK ((1u<<V41_DEMAND_BITS)-1u)
static inline __attribute__((always_inline)) uint32_t v41_density(int16_t sample) {
    int32_t target=((int32_t)sample*V39_SLOPE+512)>>10;
    if(target < -2*V39_STEP) target=-2*V39_STEP;
    if(target > 2*V39_STEP) target=2*V39_STEP;
    const int offset=target < -V39_STEP ? -2 : target < 0 ? -1 : target < V39_STEP ? 0 : 1;
    const uint32_t demand=(uint32_t)(target-offset*V39_STEP);
    return ((uint32_t)(8+offset)<<V41_DEMAND_BITS)|demand;
}
// HP: the original first-order area recurrence, once per fixed-time cell.
// Debt is persistent across frames, initialized to zero once at PTT start.
static inline __attribute__((always_inline)) bool v41_cell(int32_t *debt, uint32_t demand) {
    int32_t e=*debt+(int32_t)demand;
    const bool high=e>=V39_STEP/2;
    if(high)e-=V39_STEP;
    *debt=e;
    return high;
}
