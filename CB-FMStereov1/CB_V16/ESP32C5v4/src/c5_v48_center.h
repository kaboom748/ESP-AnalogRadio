/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "c5_v41_density.h"
// Exact translation of the logical K8-centered demand into physical NCO codes.
// All calculations are once per MPX frame, outside the cell timing loop.
// center_x2 is one of 16 (unchanged), 18, 19, 20.
static inline __attribute__((always_inline)) uint32_t v48_translate_plan(uint32_t plan, unsigned center_x2) {
    unsigned base=(plan>>V41_DEMAND_BITS)+(center_x2-16u)/2u;
    uint32_t demand=plan&V41_DEMAND_MASK;
    if(center_x2&1u){
        demand+=V39_STEP/2u;
        if(demand>=V39_STEP){demand-=V39_STEP;++base;}
    }
    return (base<<V41_DEMAND_BITS)|demand;
}
// The requested center is in half-code units. One code is 78125/2 Hz.
// Round the LO only once, to the PHY's existing integer kHz interface.
static inline uint64_t v48_lo_khz(uint64_t carrier_hz,unsigned center_x2) {
    return (carrier_hz*UINT64_C(4)-UINT64_C(78125)*center_x2+UINT64_C(2000))/UINT64_C(4000);
}
