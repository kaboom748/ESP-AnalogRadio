/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "c5_v39.h"
#include "c5_v41_density.h"
// stage 0 = K8 fixed, 1 = K8/K9, 2 = K7/K8, 3 = K8 fixed.
static inline __attribute__((always_inline)) uint32_t v47_stage_plan(unsigned stage) {
    const unsigned base=stage==2u?7u:8u;
    const uint32_t demand=(stage==1u||stage==2u)?V39_STEP/2u:0u;
    return (base<<V41_DEMAND_BITS)|demand;
}
