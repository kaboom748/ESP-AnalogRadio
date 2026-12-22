// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "LivePolar.h"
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
  alignas(16) IQ ring[2*N];
  unsigned pos;
  FAST IQ *push(IQ z) {
    pos=(pos-1)&(N-1);
    ring[pos]=ring[pos+N]=z;
    return ring+pos;
  }
};
#include "RxFilter.h"
#include "S3Fir.h"
static FAST int sx12(unsigned u){return int((u^2048u))-2048;}
struct Dsp {
  History<64> up1;
  History<16> up2;
  IQ *a,*b,z[4],input,p0,p1,p2,p3;
  int dcL,dcR,fadeQ12;
  bool monoTx;
  unsigned tagRow,tagFrac;
  LivePolar polar;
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
  FAST void stage1(){
    a=up1.push(input);
    b=up2.push(a[19]);
    z[0]=b[5]; z[1]=interp2.eval(up2);
  }
  FAST void stage2() {
    b=up2.push(interp1.eval(up1));
    z[2]=b[5]; z[3]=interp2.eval(up2);
  }
  // Four-point cubic half-sample interpolation of the two audio lanes
  // before AM modulation. Even and odd samples have matched group delay.
  FAST IQ even(IQ u){p0=p1;p1=p2;p2=p3;p3=u;return p1;}
  FAST IQ midpoint(){
    return IQ{int16_t((9*(p1.i+p2.i)-p0.i-p3.i+8)>>4),
              int16_t((9*(p1.q+p2.q)-p0.q-p3.q+8)>>4)};
  }
  static FAST int envelope(int x){
    x=x>2048?2048:x< -2048?-2048:x;
    // 85% audio modulation. The independent R tag raises its limit to 90%.
    return 2720+((x*2312+1024)>>11);
  }
  FAST uint32_t render(IQ u){
    const int u0=dualTag[tagRow],u1=dualTag[tagRow+1];
    const int tag=(80*u0+(u1-u0)*int(tagFrac)+4096)>>13;
    if(++tagFrac==80){
      tagFrac=0;
      if(++tagRow==225)tagRow=0;
    }
    // One complex envelope drives the synchronous NCO pair. Mono uses
    // the full envelope budget on the dial, without a second carrier.
    const int left=monoTx?2*envelope((int(u.i)+u.q+1)>>1):envelope(u.i);
    const int right=monoTx?0:envelope(u.q)+tag;
    return polar.render(left,right,fadeQ12,monoTx);
  }
};
static Dsp dsp;
} // namespace isb
