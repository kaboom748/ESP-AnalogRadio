// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>
#include <math.h>

// One composite polar signal drives both hardware tone generators. The
// carrier references are dial+12 kHz in stereo and dial in mono. The FM
// setup supplies K=9.5 at that reference, with one 39062.5 Hz step per K.
#ifndef AM_ASK_STEP_DB
#define AM_ASK_STEP_DB 0.25f
#endif

namespace isb {
namespace live_polar_detail {
struct XY { int16_t x,y; };
struct Tables {
  XY beat[24], phase[1024];
  uint16_t attenuation[2551];
};
// Zero-initialized writable data stays in BSS instead of DROM. Use a
// single instance across translation units in the C++17 sketch.
inline Tables tab;
} // namespace live_polar_detail

struct LivePolar {
  uint32_t phase, row, baseQ8;
  int prevX,prevY;
  uint32_t askClamped,phaseLimited;

  // Initialize once before starting either core's TX loop. No math
  // library calls, division or flash reads are needed in render().
  static void init(){
    auto &t=live_polar_detail::tab;
    constexpr double turn=6.28318530717958647693;
    for(unsigned n=0;n<24;n++){
      // theta = 12 kHz*t + 5 deg. z=L exp(-j theta)+R exp(+j theta).
      const double a=turn*(6*n+2)/144;
      t.beat[n]={int16_t(lround(16384*cos(a))),int16_t(lround(16384*sin(a)))};
    }
    for(unsigned n=0;n<1024;n++){
      const double a=turn*n/1024;
      t.phase[n]={int16_t(lround(16384*cos(a))),int16_t(lround(16384*sin(a)))};
    }
    // Linear envelope, 4 units per entry. Full scale is the maximum
    // L+R including the right channel ID. The slope is a bench model.
    t.attenuation[0]=127*256;
    for(unsigned n=1;n<=2550;n++){
      double q=(20.0*256.0/AM_ASK_STEP_DB)*log10(2550.0/n);
      t.attenuation[n]=uint16_t(q>32512.0?32512:lround(q));
    }
  }

  void reset(unsigned baseAttenuation){
    phase=row=0;
    // FM gives the RF and BB stages plus a nominal ASK carrier level.
    // AM uses part of that headroom for positive envelope excursions.
    // The firmware never commands digital gain above ASK 0.
    const unsigned fmBase=baseAttenuation>127?127:baseAttenuation;
    // 20 log10(10200/5440) dB in Q8 ASK codes. A board with less
    // reserved headroom keeps the full FM code as its peak limit.
    // The modulation reference stays fixed across APWR changes.
#if CONFIG_IDF_TARGET_ESP32C5 || CONFIG_IDF_TARGET_ESP32S3
    constexpr unsigned crestQ8=5591u;
#else
    constexpr unsigned crestQ8=0u; // Use the FM code as the peak limit.
#endif
    baseQ8=(fmBase<<8)>crestQ8?(fmBase<<8)-crestQ8:0u;
    prevX=prevY=0;
    askClamped=phaseLimited=0;
  }

  // Entry contract: 408..5032 / 272..5168 after ID, or mono 816..10064
  // and right zero. Fade is a unipolar Q12 value in [0,4096]. Return
  // K in bits 3:0, positive integer attenuation in bits 14:8. The writer
  // duplicates the fine code and negates ASK for BOTH tone registers.
  inline __attribute__((always_inline)) uint32_t render(int left,int right,int fadeQ12,bool mono){
    const auto &t=live_polar_detail::tab;
    int x=left, y=0;
    if(!mono){
      auto b=t.beat[row];
      if(++row==24)row=0;
      x=((left+right)*b.x+8192)>>14;
      y=((right-left)*b.y+8192)>>14;
    }
    // Rotate the target by minus the cumulative hardware phase. Select
    // the nearest endpoint on the four allowed K steps. No angle unwrap
    // or division by the envelope is required, including at a null.
    auto v=t.phase[(phase+(1u<<21))>>22];
    int dot=x*v.x+y*v.y, cross=y*v.x-x*v.y;
    const bool neg=cross<0;
    int mag=neg?-cross:cross;
    const bool wide=dot<mag-(mag>>3); // cot(2*pi*39062.5/288000) ~= 7/8
    if(dot<(mag>>2)+(mag>>4)-(mag>>6))++phaseLimited;
    // Half a K step advances 625/9216 turns. Modulo 2^32 deliberately
    // retains all phase debt. The midpoint is used for the ASK hold.
    const int step=wide?873813333:291271111;
    const int delta=neg?-step:step;
    const uint32_t mid=phase+uint32_t(delta/2);
    phase+=uint32_t(delta);
    const unsigned k=neg?(wide?8:9):(wide?11:10);
    const auto m=t.phase[(mid+(1u<<21))>>22];
    int amp=((prevX+x)*m.x+(prevY+y)*m.y+16384)>>15;
    prevX=x;prevY=y;
    amp=amp<0?0:amp>10200?10200:amp;
    const unsigned idx=(unsigned(amp)*unsigned(fadeQ12)+8192u)>>14;
    unsigned q=baseQ8+t.attenuation[idx];
    if(q>(127u<<8)){q=127u<<8;++askClamped;}
    // Memoryless nearest-step ASK. A constant target always gives
    // the same hardware attenuation code on both oscillators.
    const unsigned loss=(q+128u)>>8;
    return (loss<<8)|k;
  }
};
} // namespace isb
