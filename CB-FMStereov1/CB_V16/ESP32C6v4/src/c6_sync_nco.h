/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
/* Strict synchronous-command variant: both coarse words are fixed at 2.
 * Native NCO step 39062.5 Hz; four codes K8..K11; centre K9.5.
 * Nominal full-scale deviation = 1.5 * 39062.5 = 58593.75 Hz. */
#define C6_TX_NCO_STEP_HZ_X2 78125u
#define C6_SYNC_MIN_K 8u
#define C6_SYNC_MAX_K 11u
#define C6_SYNC_INITIAL_K 9u
#define C6_SYNC_CENTER_X2 19u
#define C6_SYNC_CODE_COUNT (C6_SYNC_MAX_K-C6_SYNC_MIN_K+1u)
/* Centre offset = 19 * 78125 / 4 Hz = 371093.75 Hz.
 * Keep quarter-Hz units until rounding the LO to its native 1 kHz grid. */
static inline uint32_t c6_sync_lo_khz(uint32_t carrier_hz) {
    const uint64_t lo_x4=4ull*carrier_hz-(uint64_t)C6_SYNC_CENTER_X2*C6_TX_NCO_STEP_HZ_X2;
    return (uint32_t)((lo_x4+2000u)/4000u);
}
