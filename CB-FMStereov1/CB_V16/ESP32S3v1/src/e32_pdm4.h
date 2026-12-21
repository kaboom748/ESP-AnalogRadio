/* SPDX-License-Identifier: GPL-3.0-or-later
 * PCM12 hybrid pulse plan on the native ESP32 120 kHz multiplex clock.
 * Area is signed (NCO steps × CPU cycles) with denominator 2047.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "e32_tx_radio.h"

enum {
    E32_HY_CELLS = 4,
    E32_HY_CELL = 500,
    E32_HY_FRAME = E32_HY_CELLS * E32_HY_CELL,
    E32_HY_SCALE = 2047,
    E32_HY_CELL_AREA = E32_HY_CELL * E32_HY_SCALE,
    E32_HY_FRAME_AREA = E32_HY_FRAME * E32_HY_SCALE,
    E32_HY_MAX_WIDTH = 1200,
    E32_HY_MIN_WIDTH = 96
};

typedef struct { unsigned base; int target; } e32_hybrid_level_t;
typedef struct { unsigned rise, width, neighbor; bool pdm; } e32_hybrid_plan_t;

static inline __attribute__((always_inline)) e32_hybrid_level_t e32_hybrid_level(int16_t sample) {
    /* 3/51175 NCO steps per Q4 unit × 2000 cycles = 240/2047.
     * The entire signed 16-bit input fits in the K6..K10 range. */
    const int area = (int)sample * 240;
    const int distance = area < 0 ? -area : area;
    int offset = distance > 3 * E32_HY_FRAME_AREA / 2 ? 2 : distance > E32_HY_FRAME_AREA / 2;
    if (area < 0) offset = -offset;
    return (e32_hybrid_level_t){(unsigned)(E32_TX_NCO_CARRIER_CODE + offset),
                               area - offset * E32_HY_FRAME_AREA};
}

static inline __attribute__((always_inline)) e32_hybrid_plan_t e32_hybrid_plan(
        e32_hybrid_level_t level, int debt, bool previous_pdm, bool allow_pdm, unsigned minimum_width) {
    const int direction = level.target < 0 ? -1 : 1;
    const int demand = level.target * direction;
    const int oriented = debt * direction;
    const int width_area = demand + oriented;
    const unsigned neighbor = (unsigned)((int)level.base + direction);
    e32_hybrid_plan_t plan = {0, 0, level.base, false};
    if (!demand || width_area <= 0 || neighbor < E32_TX_NCO_CARRIER_CODE-2u ||
            neighbor > E32_TX_NCO_CARRIER_CODE+2u) return plan;
    plan.neighbor = neighbor;
    const int low = previous_pdm ? 350 : 400, high = previous_pdm ? 650 : 600;
    if (allow_pdm && demand >= low*E32_HY_SCALE && demand <= high*E32_HY_SCALE) {
        /* Round the cumulative neighbor area at each grid edge. Admit one
         * visit in cell 1 or 2 only; an incompatible carried error gets an
         * ordinary centered PWM pulse for this sample. Endpoints stay at base. */
        const int start = oriented*4, first = 2*E32_HY_CELL_AREA;
        if (start+demand < first && start+demand >= -first &&
            start+3*demand >= first && 4*width_area < 3*first) {
            plan.rise = start+2*demand >= first ? E32_HY_CELL : 2*E32_HY_CELL;
            plan.width = E32_HY_CELL;
            plan.pdm = true;
            return plan;
        }
    }
    unsigned width = ((unsigned)width_area + E32_HY_SCALE/2u) / E32_HY_SCALE;
    /* Quantize short corrections to a physically serviceable pulse or defer
     * them. The shared signed error repays the difference on subsequent PCM. */
    if (width < minimum_width) width = 2u*width >= minimum_width ? minimum_width : 0u;
    if (width > E32_HY_MAX_WIDTH) width = E32_HY_MAX_WIDTH;
    plan.width = width;
    plan.rise = (E32_HY_FRAME-width)/2;
    return plan;
}
