/* SPDX-License-Identifier: GPL-3.0-or-later
 * PCM12 SYNC: fixed centre and coarse group; RF LO offset uses the same centre.
 */
#pragma once
#include <stdint.h>
#define E32_TX_NCO_STEP_HZ_X2 78125u
#define E32_TX_NCO_CARRIER_CODE 8 /* legacy MPX8 only */
#define E32_TX_NCO_LEGACY_CENTER_X2 (2u * E32_TX_NCO_CARRIER_CODE)
#ifndef E32_PCM_NCO_CENTER_X2
#define E32_PCM_NCO_CENTER_X2 19u /* K9.5, fixed for Fraction-only TX */
#endif
#if E32_PCM_NCO_CENTER_X2 != 19u
#error "SYNC TX requires the fixed K9.5 centre"
#endif
#define E32_SYNC_MIN_K 8u
#define E32_SYNC_MAX_K 11u
#define E32_SYNC_INITIAL_K 9u
#if (E32_SYNC_MIN_K >> 2) != (E32_SYNC_MAX_K >> 2)
#error "SYNC TX requires a single coarse group"
#endif
/* A half-code is 78125/4 Hz, exactly 20 units of the native PLL grid
 * (1/1024 MHz). Use the exact native grid for the half-code centre:
 * integer-Hz subtraction alone can change the rounding at a tie. */
#define E32_NCO_OFFSET_HZ(center_x2) (((center_x2)*E32_TX_NCO_STEP_HZ_X2+2u)/4u)
#define E32_TX_MIN_CARRIER_HZ 2401000000u
#define E32_TX_MIN_LO_HZ (E32_TX_MIN_CARRIER_HZ-E32_NCO_OFFSET_HZ(19u))
static inline uint32_t e32_nco_lo_hz(uint32_t carrier_hz,unsigned center_x2) {
    if(center_x2==E32_TX_NCO_LEGACY_CENTER_X2)
        return carrier_hz-E32_NCO_OFFSET_HZ(center_x2); // legacy request unchanged
    const uint64_t units=((uint64_t)carrier_hz*1024u+500000u)/1000000u;
    const uint64_t lo_units=units-20u*center_x2;
    return (uint32_t)((lo_units*1000000u+512u)/1024u);
}
