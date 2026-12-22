/* SPDX-License-Identifier: GPL-3.0-or-later
 * CB AM Dual 2.0, C5 V16 coupled fine step and paired ASK. */
#pragma once
#include <stdint.h>
#include "esp_attr.h"
namespace c5nco {
struct Stage {
    uint64_t lo;
    unsigned mhz,band,native_rf,rf,bb,dc_index,rf_word,bb_word;
    unsigned apwr,ask;
    bool calibrated,checked,keyed,released;
};
extern Stage last;
extern const char *reason;
bool prepare(uint64_t centerHz,unsigned apwr);
bool key();
void IRAM_ATTR off();
bool release();
struct Cells { uint32_t fractions[4],first,second; };
extern Cells cells;
// In the timed path K8..11 always have coarse field 2. Only the two
// fractional fields change frequency. Each ASK update preserves coarse,
// gate, fine mode and all previously saved reserved bits.
inline __attribute__((always_inline)) void write(uint32_t f,uint32_t a,uint32_t b){
    const uintptr_t rf=0x600a0000u;
    asm volatile("sw %0,1064(%3)\n\t"
                 "sw %1,1052(%3)\n\t"
                 "sw %2,1056(%3)\n\t"
                 "fence iorw,iorw"
                 : : "r"(f),"r"(a),"r"(b),"r"(rf) : "memory");
}
} // namespace c5nco

