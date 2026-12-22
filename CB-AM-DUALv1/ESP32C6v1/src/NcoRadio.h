/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "c6_sync_nco.h"

namespace nco {
struct Stage {
    unsigned apwr, channel, nativeRf, rf, bb, dcIndex, rfWord, bbWord;
    unsigned baseAsk, loHz;
    bool calibrated, checked, started, released;
    const char *reason;
};
struct Registers {
    uint32_t fraction[C6_SYNC_CODE_COUNT];
    struct Pair {uint32_t first,second;} ask[128];
};
extern Registers words;
extern Stage stage;
bool prepare(uint32_t center, unsigned apwr);
bool key();
void mute();
bool release();

// K8..11 keep both coarse fields set to 2. One store changes both fine
// fields. Two consecutive stores then update the independent gain fields.
// This is a shared frequency command, not an atomic gain update.
inline __attribute__((always_inline)) void write(uint32_t f,Registers::Pair gain) {
    const uintptr_t base=0x600a0000u;
    asm volatile("sw %0,1068(%3)\n\t"
                 "sw %1,1056(%3)\n\t"
                 "sw %2,1060(%3)\n\t"
                 "fence iorw,iorw"
                 ::"r"(f),"r"(gain.first),"r"(gain.second),"r"(base):"memory");
}
} // namespace nco
