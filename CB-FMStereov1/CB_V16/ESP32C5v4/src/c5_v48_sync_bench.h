/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "c5_v41_density.h"
// Experimental synchronous bench build. Keep the original LP binary and
// descriptor protocol. Map the nominal +/-75 kHz demand linearly to the
// four fine codes K8..K11: +/-58,593.75 Hz (25/32 of nominal deviation).
// Clamp only at the extreme representable range, not at individual PDM cells.
static inline __attribute__((always_inline)) uint32_t v48_sync_bench_plan(uint32_t plan) {
    const int32_t logical=((int32_t)(plan>>V41_DEMAND_BITS)-8)*V39_STEP
                          +(int32_t)(plan&V41_DEMAND_MASK);
    const int32_t product=logical*25;
    int32_t scaled=(product>=0 ? (product+16)/32 : -((-product+16)/32));
    if(scaled>3*V39_STEP/2)scaled=3*V39_STEP/2;
    if(scaled< -3*V39_STEP/2)scaled= -3*V39_STEP/2;
    uint32_t position=(uint32_t)(scaled+3*V39_STEP/2);
    // K11 exact is 100% high of K10/K11. Never access K12.
    // No division by the NCO step in the frame hot path.
    unsigned base=8u;
    if(position>=2u*V39_STEP){base=10u;position-=2u*V39_STEP;}
    else if(position>=V39_STEP){base=9u;position-=V39_STEP;}
    uint32_t demand=position;
    return (base<<V41_DEMAND_BITS)|demand;
}
