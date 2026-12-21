/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3 synchronous PDM, nominal 39,062.5 Hz NCO grid.
 * Core 0 owns this state; one 32-bit command per MPX frame.
 */
#pragma once
#include <stdint.h>
#include "e32_nco_center.h"
#ifndef E32_PDM_CELLS
#define E32_PDM_CELLS 24u
#endif
#if E32_PDM_CELLS < 1 || E32_PDM_CELLS > 24
#error "Choose 1..24 PDM cells"
#endif
#if E32_PDM_CELLS != 18u && E32_PDM_CELLS != 24u && 2000u % E32_PDM_CELLS != 0
#error "Choose 18/24 cells or an integer divisor of the 2000-cycle MPX frame"
#endif
/* Minimum cell duration. Used for the conservative fatal-edge threshold. */
#define E32_PDM_CELL_CYCLES (2000u / E32_PDM_CELLS)
#define E32_PDM_CELL_REMAINDER (2000u % E32_PDM_CELLS)
/* PDM24: eight groups of 83 + 84 + 83, centred for minimum edge error.
 * PDM18: 8 x 111 + 112, twice per frame. No accumulated time error.
 * This also avoids a variable divide or modulo in the RF deadline loop. */
static inline __attribute__((always_inline)) uint32_t e32_pdm_cell_cycles(unsigned cell) {
#if E32_PDM_CELLS == 24u
    // Set bits at positions 1, 4, ... 22. No divide in the edge loop.
    return E32_PDM_CELL_CYCLES + ((0x492492u >> cell) & 1u);
#elif E32_PDM_CELLS == 18u
    return E32_PDM_CELL_CYCLES + (uint32_t)(cell == 8u || cell == 17u);
#else
    (void)cell;
    return E32_PDM_CELL_CYCLES;
#endif
}
#define E32_PDM_MASK ((1u << E32_PDM_CELLS) - 1u)
#define E32_PDM_BASE_SHIFT 24u
/* Original 6/102350 codes per Q4 unit scaled by exactly 25/32:
 * (6/102350)*(25/32) = 3/65504. Full-scale +/-32752
 * thus gives +/-1.5 codes = +/-58593.75 Hz at the native NCO step.
 * Keep the original weighted first-order PDM, only its RF scale changes. */
#define E32_PDM_DEN 65504u
#define E32_PDM_SAMPLE_SCALE 3
#define E32_PDM_CENTER_REM 32752
#define E32_PDM_INPUT_FULL_SCALE 32752
#define E32_PDM_MIN_CODE E32_SYNC_MIN_K
#define E32_PDM_MAX_CODE E32_SYNC_MAX_K
#if E32_PDM_CELL_REMAINDER
/* Accumulate phase in DEN * CPU-cycle units for the fractional grid. */
#define E32_PDM_RESIDUE_LIMIT (E32_PDM_DEN * (E32_PDM_CELL_CYCLES + 1u))
#define E32_PDM_RESIDUE_INIT ((E32_PDM_DEN * E32_PDM_CELL_CYCLES) / 2u)
#else
#define E32_PDM_RESIDUE_LIMIT E32_PDM_DEN
#define E32_PDM_RESIDUE_INIT (E32_PDM_DEN / 2u)
#endif
#define E32_PDM_CARRIER (E32_PCM_NCO_CENTER_X2/2u)
/* SYNC deviation (sample * 3) / 65504 NCO steps about K9.5.
 * Clamp the entire signed-16 input to the legal Q4 full scale.
 * Floor to the lower adjacent NCO and keep the nonnegative remainder.
 * At K11 use base K10 with demand == DEN, i.e. every cell high.
 * A continuous first-order accumulator bounds the integrated digital
 * quantization error to less than the longest cell, including across base-code changes.
 * PDM18 and PDM24 weight each decision by its actual scheduled duration.
 * No division is needed over the complete signed 16-bit PCM input. */
static inline __attribute__((always_inline)) uint32_t e32_pdm_plan(int16_t sample, uint32_t *residue) {
    int32_t bounded = sample;
    if (bounded < -E32_PDM_INPUT_FULL_SCALE) bounded = -E32_PDM_INPUT_FULL_SCALE;
    else if (bounded > E32_PDM_INPUT_FULL_SCALE) bounded = E32_PDM_INPUT_FULL_SCALE;
    int32_t demand = bounded * E32_PDM_SAMPLE_SCALE + E32_PDM_CENTER_REM;
    unsigned base = E32_PDM_CARRIER;
    if (demand < 0) {
        demand += (int32_t)E32_PDM_DEN; --base;
    } else if (demand >= (int32_t)E32_PDM_DEN) {
        demand -= (int32_t)E32_PDM_DEN; ++base;
    }
    uint32_t error = *residue;
    uint32_t mask = 0;
#if E32_PDM_CELL_REMAINDER
    const uint32_t short_inc = (uint32_t)demand * E32_PDM_CELL_CYCLES;
    const uint32_t short_den = E32_PDM_DEN * E32_PDM_CELL_CYCLES;
    for (unsigned cell = 0; cell < E32_PDM_CELLS; ++cell) {
        const uint32_t long_cell = e32_pdm_cell_cycles(cell) - E32_PDM_CELL_CYCLES;
        const uint32_t threshold = short_den + (long_cell ? E32_PDM_DEN : 0u);
        error += short_inc + (long_cell ? (uint32_t)demand : 0u);
        if (error >= threshold) { error -= threshold; mask |= 1u << cell; }
    }
#else
    for (unsigned cell = 0; cell < E32_PDM_CELLS; ++cell) {
        error += (uint32_t)demand;
        if (error >= E32_PDM_DEN) { error -= E32_PDM_DEN; mask |= 1u << cell; }
    }
#endif
    *residue = error;
    return (base << E32_PDM_BASE_SHIFT) | mask;
}
