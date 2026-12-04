/* SPDX-License-Identifier: GPL-3.0-or-later
 * Pure fixed-cell first-order PDM. HP only, no division in the hot path.
 * target: desired signed full-frame area in Q9, step: one NCO step over a frame.
 * debt is the cumulative error in the same units, scaled by 8 relative to
 * frame area, i.e. integrates cell demand. Each cell has equal duration.
 */
#pragma once
#include <stdint.h>
static inline __attribute__((always_inline)) uint32_t c5_pdm8_plan(
    int32_t target, int32_t step, unsigned center, int32_t *debt,
    unsigned *base) {
    if(target < -2*step) target=-2*step;
    if(target >  2*step) target= 2*step;
    const int offset=target < -step ? -2 : target < 0 ? -1 : target < step ? 0 : 1;
    *base=(unsigned)((int)center+offset);
    const int32_t demand=target-offset*step;
    int32_t e=*debt;
    uint32_t mask=0;
    // Always eight cells: no refusal, PWM or variable-width pulse.
    #pragma GCC unroll 8
    for(unsigned i=0;i<8;i++) {
        e+=demand;
        if(e>=step/2) { e-=step; mask|=1u<<i; }
    }
    *debt=e;
    return mask;
}
/* Convert mask to explicit hold/base/neighbor commands, including the
 * previous frame's final code. Only HP decides whether a change is needed. */
static inline __attribute__((always_inline)) uint32_t c5_pdm8_commands(
    unsigned base, uint32_t mask, uint32_t *previous) {
    // Internal transitions are XOR of successive cells. Cell 0 needs
    // an actual NCO comparison across frames (the base may have changed).
    const uint32_t changes=((mask^(mask<<1))&0xfeu) |
        ((base+(mask&1u)!=*previous)?1u:0u);
    *previous=base+((mask>>7)&1u);
    // Expand 8 bitmaps into alternating bits of a 16-bit command word.
    uint32_t lo=changes&~mask,hi=changes&mask;
    lo=(lo|(lo<<4))&0x0f0fu; hi=(hi|(hi<<4))&0x0f0fu;
    lo=(lo|(lo<<2))&0x3333u; hi=(hi|(hi<<2))&0x3333u;
    lo=(lo|(lo<<1))&0x5555u; hi=(hi|(hi<<1))&0x5555u;
    return lo|(hi<<1);
}
