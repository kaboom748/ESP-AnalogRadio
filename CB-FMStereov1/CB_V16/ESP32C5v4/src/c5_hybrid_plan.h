/* SPDX-License-Identifier: GPL-3.0-or-later
 * V16 ESP32-C5: centered first-order frequency PDM on an eight-cell grid.
 * Pure scheduling arithmetic shared by the on-device emitter and host tests.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum {
    C5_HYBRID_CELLS = 8,
    C5_HYBRID_CELL_CYCLES = 250,
    C5_HYBRID_FRAME_CYCLES = C5_HYBRID_CELLS * C5_HYBRID_CELL_CYCLES,
    C5_HYBRID_AREA_BITS = 9,
    C5_HYBRID_CELL_AREA = C5_HYBRID_CELL_CYCLES * (1 << C5_HYBRID_AREA_BITS),
    C5_HYBRID_FRAME_AREA = C5_HYBRID_CELLS * C5_HYBRID_CELL_AREA
};

/* target_area_q9 is the signed residual relative to the nearest NCO code,
 * integrated over one MPX frame, in (NCO step x CPU cycle) with 9 fraction
 * bits. phase_debt_q9 is ideal area minus emitted area in the same units.
 *
 * Bit 0 is the earliest cell; a 1 holds the neighboring NCO code in the
 * direction of the target. A refusal leaves neighbor_mask untouched. The
 * caller owns the single phase debt and charges the measured RF dwell time.
 */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((always_inline))
#endif
static inline bool c5_hybrid_plan(
        int32_t target_area_q9, int32_t phase_debt_q9, bool was_pdm,
        uint8_t *neighbor_mask) {
    const int32_t enter_min = C5_HYBRID_FRAME_AREA / 5;       /* 20% */
    const int32_t enter_max = C5_HYBRID_FRAME_AREA * 3 / 10;  /* 30% */
    const int32_t hold_min = C5_HYBRID_FRAME_AREA * 7 / 40;   /* 17.5% */
    const int32_t hold_max = C5_HYBRID_FRAME_AREA * 13 / 40;  /* 32.5% */
    const int32_t max_area = was_pdm ? hold_max : enter_max;
    if (!neighbor_mask || target_area_q9 < -max_area || target_area_q9 > max_area)
        return false;
    const int32_t demand = target_area_q9 < 0 ? -target_area_q9 : target_area_q9;
    if (demand < (was_pdm ? hold_min : enter_min) ||
        phase_debt_q9 < -C5_HYBRID_CELL_AREA / 2 ||
        phase_debt_q9 > C5_HYBRID_CELL_AREA / 2)
        return false;

    /* Ideal cumulative neighbor time after n cells, scaled by eight:
     * initial + n*demand. Rounding to the nearest whole cell changes the
     * output count at 0.5, 1.5, 2.5 ... cell areas. Compare directly with
     * those thresholds to avoid a per-cell planning loop or division.
     */
    const int32_t initial = (target_area_q9 < 0 ? -phase_debt_q9 : phase_debt_q9)
                          * C5_HYBRID_CELLS;
    const int32_t first = C5_HYBRID_FRAME_AREA / 2;
    const int32_t second = C5_HYBRID_FRAME_AREA + first;
    const int32_t third = 2 * C5_HYBRID_FRAME_AREA + first;

    /* Zero-based cell indices: first pulse at 1 or 2, second at 5 or 6,
     * with no third pulse in the frame. This brackets each 250-cycle visit
     * by the reference code and leaves the frame boundary free of pulses.
     */
    if (initial + demand >= first || initial + 3 * demand < first ||
        initial + 5 * demand >= second || initial + 7 * demand < second ||
        initial + 8 * demand >= third)
        return false;

    const bool early_first = initial + 2 * demand >= first;
    const bool early_second = initial + 6 * demand >= second;
    /* The (2,5) pair leaves only two contiguous cells between pulses.
     * The UART/DSP/credit pump needs a longer uninterrupted opportunity.
     */
    if (!early_first && early_second)
        return false;
    *neighbor_mask = (uint8_t)((early_first ? 0x02u : 0x04u) |
                               (early_second ? 0x20u : 0x40u));
    return true;
}
