// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Arduino.h>
namespace isb {
static uint32_t rxStep;
#include "Tables.h"
#define FAST inline __attribute__((always_inline))
#define HOT IRAM_ATTR __attribute__((noinline,optimize("O3")))

struct IQ { int16_t i,q; };
#include "DualTables.h"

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
  IQ *a,*b,z[4],input,p0,p1,p2,p3;
  int sumL,sumR;
  int dcL,dcR;
  bool monoTx;
  unsigned basisRow,tagRow,tagFrac,clip;
  FAST int removeDC(int x,int &m){
    int d=x*16384-m;
    m+=(d+512)>>10; // 5.6 Hz DC blocker before the paired interpolation filters
    return (d+8192)>>14;
  }
  // Direct PCM clients must band-limit both inputs to 9 kHz as the panel does.
  FAST void load(const uint8_t* v){
    int l=0,r=0;
    if(v){
      l=sx12(v[0]|((v[1]&15u)<<8));
      r=sx12((v[1]>>4)|(v[2]<<4));
    }
    l=removeDC(l,dcL);r=removeDC(r,dcR);
    input=IQ{int16_t(l),int16_t(r)};
  }
  // Spread the 38-tap odd phase across output slots. Each partial sum
  // uses the original Q14 coefficients, with one rounding at the end.
  template<int Start,int End> FAST void taps(){
    int l=Start==0?8192:sumL, r=Start==0?8192:sumR;
    #pragma GCC unroll 8
    for(int k=Start;k<End;k++){
      l+=(a[k].i+a[37-k].i)*hb1[k];
      r+=(a[k].q+a[37-k].q)*hb1[k];
    }
    sumL=l;sumR=r;
  }
  FAST void start(){
    a=up1.push(input); b=up2.push(a[19]); z[0]=b[5];
  }
  FAST void finish(){
    b=up2.push(IQ{int16_t(sumL>>14),int16_t(sumR>>14)});
  }
  // Four-point cubic half-sample interpolation of the two audio lanes
  // before AM modulation. Even and odd samples have matched group delay.
  FAST IQ even(IQ u){p0=p1;p1=p2;p2=p3;p3=u;return p1;}
  FAST IQ midpoint(){
    return IQ{int16_t((9*(p1.i+p2.i)-p0.i-p3.i+8)>>4),
              int16_t((9*(p1.q+p2.q)-p0.q-p3.q+8)>>4)};
  }
  unsigned minAsk,maxAsk,transitions,limited;
  int x,y,absX,absY,logLoss,vectorPhase,vectorLoss;
  unsigned ratio;
  int fade; // signed Q8 loss applied to the start and end ramps only
  static FAST int envelope(int x){
    x=x>2048?2048:x< -2048?-2048:x;
    return 2720+((x*2312+1024)>>11);
  }
  FAST void project(IQ u){
    const IQ basis=angleBasis[basisRow];
    const int u0=dualTag[tagRow],u1=dualTag[tagRow+1];
    const int tag=(80*u0+(u1-u0)*int(tagFrac)+4096)>>13;
    if(++basisRow==24)basisRow=0;
    if(++tagFrac==80){tagFrac=0;if(++tagRow==225)tagRow=0;}
    // Mono uses the same pair of NCOs and the same ASK modulator.
    if(monoTx){x=2*envelope((int(u.i)+u.q+1)>>1);y=0;}
    else{
      const int left=envelope(u.i),right=envelope(u.q)+tag;
      x=((left+right)*basis.i+8192)>>14;
      y=((right-left)*basis.q+8192)>>14;
    }
  }
  FAST void normalize(){
    absX=x<0?-x:x;absY=y<0?-y:y;
    unsigned a=absX>=absY?absX:absY;
    unsigned b=absX>=absY?absY:absX;
    if(!a)a=1;
    unsigned exp=0;
    if(a<64u){exp=8;a<<=8;}
    if(a<1024u){exp+=4;a<<=4;}
    if(a<4096u){exp+=2;a<<=2;}
    if(a<8192u){++exp;a<<=1;}
    const PolarScale m=majorAxis[(a>>4)-512u];
    const unsigned r=((b<<exp)*m.reciprocal+16384u)>>15;
    ratio=r>512?512:r;
    logLoss=m.loss+int(exp)*octaveQ8;
  }
  FAST void polar(){
    const auto c=minorAxis[ratio];
    int angle=absX<absY?16384-c.angle:c.angle;
    if(x<0)angle=32768-angle;
    vectorPhase=y<0?-angle:angle;
    int loss=logLoss+c.loss+fade;
    if(loss<0){loss=0;++clip;}
    if(loss>(127<<8)){loss=127<<8;++limited;}
    vectorLoss=loss;
  }
};
static Dsp dsp;
} // namespace isb
