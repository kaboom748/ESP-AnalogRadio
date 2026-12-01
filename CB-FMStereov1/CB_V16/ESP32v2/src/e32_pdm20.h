/* SPDX-License-Identifier: GPL-3.0-or-later
 * Pure PDM for the classic ESP32 native 39,062.5 Hz NCO grid.
 * Core 0 owns this state; one 32-bit command per MPX frame.
 */
#pragma once
#include <stdint.h>
#include "e32_nco_center.h"
#ifndef E32_PDM_CELLS
#define E32_PDM_CELLS 18u
#endif
#if E32_PDM_CELLS < 1 || E32_PDM_CELLS > 24
#error "Choose 1..24 PDM cells"
#endif
#if E32_PDM_CELLS != 18u && 2000u % E32_PDM_CELLS != 0
#error "Choose 18 cells or an integer divisor of the 2000-cycle MPX frame"
#endif
/* Minimum cell duration. Used for the conservative fatal-edge threshold. */
#define E32_PDM_CELL_CYCLES (2000u / E32_PDM_CELLS)
#define E32_PDM_CELL_REMAINDER (2000u % E32_PDM_CELLS)
/* PDM18: 8 x 111 + 112, twice per frame. No accumulated time error.
 * This also avoids a variable divide or modulo in the RF deadline loop. */
static inline __attribute__((always_inline)) uint32_t e32_pdm_cell_cycles(unsigned cell) {
#if E32_PDM_CELLS == 18u
    return E32_PDM_CELL_CYCLES + (uint32_t)(cell == 8u || cell == 17u);
#else
    (void)cell;
    return E32_PDM_CELL_CYCLES;
#endif
}
#define E32_PDM_MASK ((1u << E32_PDM_CELLS) - 1u)
#define E32_PDM_BASE_SHIFT 24u
#if E32_PCM_NCO_CENTER_X2 == 19u
#define E32_PDM_DEN 102350u /* exact half-code centre: no half-step rounding */
#define E32_PDM_SAMPLE_SCALE 6
#define E32_PDM_CENTER_REM 51175
#define E32_PDM_MIN_CODE 7u
#define E32_PDM_MAX_CODE 12u
#else
#define E32_PDM_DEN 51175u
#define E32_PDM_SAMPLE_SCALE 3
#define E32_PDM_CENTER_REM 0
#define E32_PDM_MIN_CODE 6u
#define E32_PDM_MAX_CODE 10u
#endif
#if E32_PDM_CELL_REMAINDER
/* Accumulate phase in DEN * CPU-cycle units for the fractional grid. */
#define E32_PDM_RESIDUE_LIMIT (E32_PDM_DEN * (E32_PDM_CELL_CYCLES + 1u))
#define E32_PDM_RESIDUE_INIT ((E32_PDM_DEN * E32_PDM_CELL_CYCLES) / 2u)
#else
#define E32_PDM_RESIDUE_LIMIT E32_PDM_DEN
#define E32_PDM_RESIDUE_INIT (E32_PDM_DEN / 2u)
#endif
#define E32_PDM_CARRIER (E32_PCM_NCO_CENTER_X2/2u)
/* Original deviation (sample * 3) / 51175 NCO steps, translated
 * to the configured centre (K9.5 or original K8).
 * Floor to the lower adjacent NCO and keep the nonnegative remainder.
 * A continuous first-order accumulator bounds the integrated digital
 * quantization error to less than the longest cell, including across base-code changes.
 * PDM18 weights each decision by its scheduled 111/112-cycle duration.
 * No division is needed over the complete signed 16-bit PCM input. */
static inline __attribute__((always_inline)) uint32_t e32_pdm_plan(int16_t sample, uint32_t *residue) {
    int32_t demand = (int32_t)sample * E32_PDM_SAMPLE_SCALE + E32_PDM_CENTER_REM;
    unsigned base = E32_PDM_CARRIER;
    if (demand < 0) {
        demand += (int32_t)E32_PDM_DEN; --base;
        if (demand < 0) { demand += (int32_t)E32_PDM_DEN; --base; }
    } else if (demand >= (int32_t)E32_PDM_DEN) {
        demand -= (int32_t)E32_PDM_DEN; ++base;
#if E32_PCM_NCO_CENTER_X2 == 19u
        if (demand >= (int32_t)E32_PDM_DEN) { demand -= (int32_t)E32_PDM_DEN; ++base; }
#endif
    }
    uint32_t error = *residue;
    uint32_t mask = 0;
#if E32_PDM_CELL_REMAINDER
    const uint32_t short_inc = (uint32_t)demand * E32_PDM_CELL_CYCLES;
    const uint32_t short_den = E32_PDM_DEN * E32_PDM_CELL_CYCLES;
    for (unsigned cell = 0; cell < E32_PDM_CELLS; ++cell) {
        const uint32_t long_cell = (uint32_t)(cell == 8u || cell == 17u);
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
