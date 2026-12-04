/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "c6_pdm10.h"
#include "c6_pdm10_tables.h"
// Exact original V18 stereo FIR, split into seven two-tap stages.
// LP supplies unpacked pairs plus the original pilot/RDS and difference table.
namespace c6_pdm10_dsp {
struct alignas(4) Stereo {int16_t left,right;};
struct State {Stereo history[32];unsigned at,phase;};
struct Work {const Stereo *samples;const int16_t *coeff;int32_t l,r;uint32_t aux;bool filter;};
static inline __attribute__((always_inline)) void begin(State &s,Work &w,const volatile c6_pdm_input_t &input){
    unsigned phase=s.phase;
    if(phase>=10u){
        const uint32_t packed=input.stereo;
        const Stereo p={int16_t(packed),int16_t(packed>>16)};
        s.at=(s.at+1u)&15u;
        s.history[s.at]=s.history[s.at+16u]=p;
        phase-=10u;
    }
    w.samples=&s.history[s.at+16u];w.aux=input.aux;w.filter=phase!=0u;
    w.coeff=&c6_pdm10_tables::Fir[phase][0];
    if(w.filter){w.l=512;w.r=512;}
    else{w.l=(int32_t)w.samples[-7].left*16;w.r=(int32_t)w.samples[-7].right*16;}
    s.phase=phase+3u;
}
static inline __attribute__((always_inline)) void two_taps(Work &w){
    if(!w.filter)return;
    const Stereo *p=w.samples;const int16_t *c=w.coeff;
    int32_t l=w.l,r=w.r;
#if defined(__riscv)
    // Same signed-halfword arithmetic and accumulation order as the original.
    asm("lh t0,0(%[c])\n\tlh t1,0(%[p])\n\tlh t2,2(%[p])\n\t"
        "mul t1,t1,t0\n\tmul t2,t2,t0\n\tadd %[l],%[l],t1\n\tadd %[r],%[r],t2\n\t"
        "lh t0,2(%[c])\n\tlh t1,-4(%[p])\n\tlh t2,-2(%[p])\n\t"
        "mul t1,t1,t0\n\tmul t2,t2,t0\n\tadd %[l],%[l],t1\n\tadd %[r],%[r],t2\n\t"
        : [l] "+&r"(l),[r] "+&r"(r) : [p] "r"(p),[c] "r"(c) : "t0","t1","t2","memory");
#else
    l+=p[0].left*c[0];r+=p[0].right*c[0];l+=p[-1].left*c[1];r+=p[-1].right*c[1];
#endif
    w.l=l;w.r=r;w.samples=p-2;w.coeff=c+2;
}
static inline __attribute__((always_inline)) int16_t finish(const Work &w){
    const int32_t l=w.filter?w.l>>10:w.l,r=w.filter?w.r>>10:w.r;
    const int32_t diff=(((l-r)>>1)*int16_t(w.aux>>16)+4096)>>13;
    const int32_t mpx=((l+r+diff)>>1)+int16_t(w.aux);
    if(mpx>C6_TX_MPX_Q4_FULL_SCALE)return C6_TX_MPX_Q4_FULL_SCALE;
    if(mpx<-C6_TX_MPX_Q4_FULL_SCALE)return -C6_TX_MPX_Q4_FULL_SCALE;
    return (int16_t)mpx;
}
}
