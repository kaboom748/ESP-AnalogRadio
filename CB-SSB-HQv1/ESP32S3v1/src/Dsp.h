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
#include "S3Hilbert.h"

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
  S3Hilbert raw;
  History<64> up1;
  History<16> up2;
  IQ *a, *b;
  IQ z[4], delay, last;
  int dcL,dcR,gain,ei,eq,limit;
  int64_t hSum;
  unsigned ph,step,clip,mark;
  int safePeak;
  unsigned limitedPairs;
  int balanceReal,balanceImag;

  FAST int removeDC(int x,int &m){
    int d=x*16384-m;
    m+=(d+128)>>8; // ~22 Hz at 36 kHz
    return (d+8192)>>14;
  }
  FAST void load(const uint8_t* v) {
    int l=0,r=0;
    if(v){
      l=sx12(v[0]|((v[1]&15u)<<8));
      r=sx12((v[1]>>4)|(v[2]<<4));
    }
    l=removeDC(l,dcL); r=removeDC(r,dcR);
    raw.push(IQ{int16_t(l+r),int16_t(r-l)});
    hSum=16384;
  }
  // h[+k] = 2*w[k]/(pi*k) for odd k. Real path has the same 255-sample delay.
  // H(R-L) gives a positive-frequency analytic signal for R and negative for L.
  template<unsigned PART> FAST void hilbertPart(){hSum+=raw.dot<PART>();}
  FAST void stage1() {
    a=up1.push(IQ{raw.delayed(),int16_t(hSum>>15)});
    b=up2.push(a[19]);
    z[0]=b[5]; z[1]=odd<5>(b,hb2);
  }
  FAST void stage2() {
    b=up2.push(odd<19>(a,hb1));
    z[2]=b[5]; z[3]=odd<5>(b,hb2);
  }
  // 32-bit complex translation moves the analog LO and its image out of
  // the wanted ISB channel. First-order error feedback shapes PBUS rounding.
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
    // Small carrier reference for coherent independent-sideband reception.
    // Independent marker 17.5 kHz below centre, after the interpolator.
    // It validates tuning even when a musical note dominates the carrier.
    unsigned j2=mark>>22;mark-=521957831u;
    u.i+=768+((sine[(j2+256)&1023]*480+8192)>>14);
    u.q+=((sine[j2]*480+8192)>>14);
    int i=(u.i*c-u.q*s+8192)>>14;
    int q=(u.i*s+u.q*c+8192)>>14;
    // Three-tap approximation of inverse hold response, at 144 kpair/s.
    int x=delay.i+((2*delay.i-i-last.i+8)>>4);
    int y=delay.q+((2*delay.q-q-last.q+8)>>4);
    last=delay; delay=IQ{int16_t(i),int16_t(q)};
    // Cancel part of the conjugate image created by the two TXDC axes.
    // z' = z + b conjugate(z). Both components use the same original pair.
    const int ci=(balanceReal*x+balanceImag*y+8192)>>14;
    const int cq=(balanceImag*x-balanceReal*y+8192)>>14;
    x+=ci;y+=cq;
    // Rare transients: reduce both axes together, preserving the phase.
    // Scale is Q14. safePeak * 16384 only runs when safePeak < peak.
    const int ax=x<0?-x:x,ay=y<0?-y:y;
    const int peak=ax>ay?ax:ay;
    if(peak>safePeak){
      int k=(safePeak<<14)/peak;
      x=(x*k+8192)>>14;y=(y*k+8192)>>14;
      ++limitedPairs;
    }
    // Rotate feedback near the IF to minimize quantization noise in band.
    int ii=(ei*164-eq*195)>>8;
    eq=(ei*195+eq*164)>>8;
    ei=ii;
    return Codes{quant(x,ei),quant(y,eq)};
  }
};
static Dsp dsp;
// Called once at boot before either RF stream may start.
static bool simdSelfTest(){return checkHilbert(dsp.raw);}
} // namespace isb


