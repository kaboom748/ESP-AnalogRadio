#pragma once
#include "TxLevel.h"
#include <Arduino.h>
namespace isb {
static uint32_t rxStep;
#include "Tables.h"
#define FAST inline __attribute__((always_inline))
#define HOT IRAM_ATTR __attribute__((noinline,optimize("O3")))

struct IQ { int16_t i,q; };
struct Codes { int i,q; };

// Delay paths are duplicated so there is no modulo in an inner product.
template <unsigned N> struct History {
  IQ ring[2*N];
  unsigned pos;
  FAST IQ *push(IQ z) {
    pos=(pos-1)&(N-1);
    ring[pos]=ring[pos+N]=z;
    return ring+pos;
  }
};
template <int N> static FAST IQ odd(const IQ* p,const int16_t* h) {
  int a=8192,b=8192;
  #pragma GCC unroll 20
  for(int k=0;k<N;k++){
    a+=(p[k].i+p[2*N-1-k].i)*h[k];
    b+=(p[k].q+p[2*N-1-k].q)*h[k];
  }
  return IQ{int16_t(a>>14),int16_t(b>>14)};
}
static FAST int sx12(unsigned u){return int((u^2048u))-2048;}
struct Dsp {
  History<64> up1;
  History<16> up2;
  IQ *a,*b,z[4],input,delay,last;
  int dcL,dcR,gain,ei,eq,limit;
  unsigned ph,step,clip,pilot;
  FAST int removeDC(int x,int &m){
    int d=x*16384-m;
    m+=(d+512)>>10; // 5.6 Hz, upstream of the pilot
    return (d+8192)>>14;
  }
  FAST void load(const uint8_t* v){
    int l=0,r=0;
    if(v){
      l=sx12(v[0]|((v[1]&15u)<<8));
      r=sx12((v[1]>>4)|(v[2]<<4));
    }
    l=removeDC(l,dcL);r=removeDC(r,dcR);
    input=IQ{int16_t(l),int16_t(r)};
  }
  FAST void stage1(){
    a=up1.push(input);
    b=up2.push(a[19]);
    z[0]=b[5]; z[1]=odd<5>(b,hb2);
  }
  FAST void stage2() {
    b=up2.push(odd<19>(a,hb1));
    z[2]=b[5]; z[3]=odd<5>(b,hb2);
  }
  // 32-bit complex translation moves the analog LO and its image out of
  // the wanted AM channel. First-order error feedback shapes 10-bit rounding.
  FAST int quant(int x,int &err) {
    int t=x*gain+err;
    int n=(t+txUnit/2)>>txFraction;
    if(n>limit || n< -limit) { ++clip; err=0; return n>0?limit:-limit; }
    err=t-n*txUnit;
    return n;
  }
  FAST Codes render(IQ u){
    unsigned j=ph>>22; ph+=step;
    int c=sine[(j+256)&1023],s=sine[j];
    // 47 CFR 73.128(c)(8). Interpolate L,R first, then add the 25 Hz pilot
    // inside the phase law. L advances phase. R retards it. No ISB markers.
    const int l=u.i>2048?2048:u.i< -2048?-2048:u.i;
    const int r=u.q>2048?2048:u.q< -2048?-2048:u.q;
    int env=5900+(((l+r)*1357+512)>>10); // 92% symmetric modulation
    int dif=(((l-r)*1357+512)>>10)+((295*sine[pilot>>22]+8192)>>14);
    pilot+=745654u; // 144000 / 5760, error below 0.00002 Hz
    // The input limiter ensures env >=472 and |dif|/env < 1. Put the
    // squared norm in [2^24,2^26) to interpolate a reciprocal sqrt in RAM.
    int p=env*env+dif*dif;
    int e=env;
    if(p>=67108864){p>>=2;e=(e+1)>>1;}
    else {
      if(p<1048576){p*=16;e*=4;}
      if(p<4194304){p*=4;e*=2;}
      if(p<16777216){p*=4;e*=2;}
    }
    int h=(p>>18)-64,frac=(p>>4)&16383;
    int inv=normTable[h]+(((normTable[h+1]-normTable[h])*frac+8192)>>14);
    int cosine=(e*inv+2048)>>12;
    u.i=int16_t((env*cosine+8192)>>14);
    u.q=int16_t((dif*cosine+8192)>>14);
    int i=(u.i*c-u.q*s+8192)>>14;
    int q=(u.i*s+u.q*c+8192)>>14;
    // Three-tap approximation of inverse hold response, at 144 kpair/s.
    int x=delay.i+((2*delay.i-i-last.i+8)>>4);
    int y=delay.q+((2*delay.q-q-last.q+8)>>4);
    last=delay; delay=IQ{int16_t(i),int16_t(q)};
    // Rotate feedback near the IF to minimize quantization noise in band.
    int ii=(ei*164-eq*195)>>8;
    eq=(ei*195+eq*164)>>8;
    ei=ii;
    return Codes{quant(x,ei),quant(y,eq)};
  }
};
static Dsp dsp;
} // namespace isb


