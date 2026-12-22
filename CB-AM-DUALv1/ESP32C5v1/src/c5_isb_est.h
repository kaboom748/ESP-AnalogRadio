// SPDX-License-Identifier: GPL-3.0-or-later
// ESP32-C5 V16 c5_rx.c register conventions, adapted for dual AM.
// Gated 80 MS/s IQ accumulation, NOT a raw ADC dump or a GDMA stream.
// Include in a single translation unit with V16 c5_radio.c linked.
#pragma once
#include <stdint.h>
#include "c5_radio.h"
#include "esp_cpu.h"
#include "esp_wifi.h"
#include "esp_rom_sys.h"
#include "soc/soc.h"

#if !CONFIG_IDF_TARGET_ESP32C5 || CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ != 240 || CONFIG_PM_ENABLE
#error "C5 dual AM requires the fixed 240 MHz ESP32-C5 profile"
#endif
#ifndef C5_ISB_EST_N
#define C5_ISB_EST_N 512
#endif

namespace est {
constexpr unsigned window=C5_ISB_EST_N, period=240000000u/48000u;
static_assert(window==32 || window==64 || window==128 || window==256 || window==512);
constexpr unsigned shift=__builtin_ctz(window)+2u;  // (64 * sum) / (4 * N) = ADC Q4
constexpr uint32_t ctrl0=0x600a044cu, ctrl1=0x600a0450u;
constexpr uint32_t iSum=0x600a0464u, qSum=0x600a0468u;
constexpr uint32_t statusReg=0x600a047cu, done=1u<<16;
struct EstStats {
  uint32_t fault, late, peak, samples, cycles, timeout, gain, active, stale;
  uint32_t updates, gainMin, gainMax, inputPeak;
};
static EstStats rx_stats;
// FM V16's gain rows are selected with the hardware force bit held high.
// Use the chip's own ceiling. No board calibration or retained gain is needed.
struct GainState {
  unsigned ceiling,count,peak,hot,rails,weak;
  bool automatic,locked;
  uint16_t scale[84]; // inverse relative row amplitude, Q10
};
static GainState ag;
static void initGain(){
  ag={};
  ag.automatic=c5_radio_rx_gain_automatic();
  ag.ceiling=c5_radio_rx_gain_maximum();
  rx_stats.gain=rx_stats.gainMin=rx_stats.gainMax=c5_radio_rx_gain_index();
  // Approximate the relative gain change at 1 dB/row, never absolute dBm.
  // Choose the middle of the available range as the reporting reference.
  // Precompute outside the interrupt-masked sampler (including all FP work).
  float v=1024.f;
  unsigned mid=ag.ceiling/2;
  for(unsigned j=mid;j<=ag.ceiling;++j,v*=0.891250938f)
    ag.scale[j]=uint16_t(v+0.5f);
  v=1024.f;
  for(unsigned j=mid;j;--j){
    v*=1.122018454f;
    ag.scale[j-1]=v>=65535.f?65535u:uint16_t(v+0.5f);
  }
}
// The caller supplies the DSP's smoothed magnitude, before audio AGC.
// Keep the detector, audio and PCMR lock bit independent of this readout.
static inline __attribute__((always_inline)) unsigned pcmrLevel(unsigned level,bool locked){
  ag.locked=locked;
  unsigned x=((level>65535u?65535u:level)*ag.scale[rx_stats.gain]+512u)>>10;
  return x>30000u?30000u:x;
}
static inline __attribute__((always_inline)) void observeGain(int a,int b,int i,int q){
  if(!ag.automatic)return;
  // Raw Q4 for rail detection, DC-removed IQ for the ordinary gain loop.
  unsigned x=unsigned(a<0?-a:a),y=unsigned(b<0?-b:b);
  unsigned raw=x>y?x:y;
  if(raw>rx_stats.inputPeak)rx_stats.inputPeak=raw;
  ag.rails=raw>=8100u?ag.rails+1u:0u;
  x=unsigned(i<0?-i:i);y=unsigned(q<0?-q:q);
  unsigned peak=x>y?x:y;
  if(peak>ag.peak)ag.peak=peak;
  if(peak>=2048u)++ag.hot;
  int change=0;
  if(ag.rails>=4u)change=-6;
  else if(++ag.count<307u)return;
  else if(ag.hot>=4u)change=ag.peak>6144u?-3:-1;
  else if(ag.peak<(ag.locked?480u:768u)){
    // A 6.4 ms window. Acquire quickly while unlocked. Once locked,
    // require four weak windows and advance one row at most every 25.6 ms.
    if(++ag.weak>=(ag.locked?4u:2u))
      change=(!ag.locked && ag.peak<256u)?2:1;
  }else ag.weak=0;
  ag.count=ag.peak=ag.hot=0;
  if(!change)return;
  ag.weak=ag.rails=0;
  int target=int(rx_stats.gain)+change;
  if(target<0)target=0;
  if(target>int(ag.ceiling))target=int(ag.ceiling);
  if(unsigned(target)==rx_stats.gain || !c5_radio_rx_gain_update(unsigned(target)))return;
  unsigned row=c5_radio_rx_gain_index();
  rx_stats.gain=row;
  if(row<rx_stats.gainMin)rx_stats.gainMin=row;
  if(row>rx_stats.gainMax)rx_stats.gainMax=row;
  ++rx_stats.updates;
}
static wifi_promiscuous_filter_t savedFilter;
static bool owned;
static uint32_t old0,old1,arm,step;
static int order;

static inline __attribute__((always_inline)) void control(uint32_t val) {
  REG_WRITE(ctrl1,val);
  asm volatile("fence iorw,iorw" ::: "memory");
}
static inline uint32_t rx_step(){return step;}
static void rx_stop(){
  if(!owned)return;
  control(arm);
  esp_rom_delay_us(1);
  control(arm&~1u);
  REG_WRITE(ctrl0,old0);
  control(old1);
  owned=false;
  (void)esp_wifi_set_promiscuous_filter(&savedFilter);
  c5_radio_idle();
}
static esp_err_t rx_start(uint64_t hz,int32_t fine,int gain=-1,int qOrder=1){
  rx_stop();
  rx_stats={};
  if(fine< -50000 || fine>50000 || gain< -1 || gain>83 ||
      (qOrder!=1 && qOrder!=-1))return ESP_ERR_INVALID_ARG;
  // Centre the LO between the two carriers. Above +38 kHz fine tuning
  // use the opposite quarter-rate IF to stay within the ±50 kHz trim.
  const int intermediate=(fine>38000)?12000:-12000;
  c5_radio_set_rx_gain(gain);
  esp_err_t rc=c5_radio_receive(hz,fine-intermediate);
  if(rc!=ESP_OK)return rc;
  const int64_t delta=int64_t(hz)+fine-int64_t(c5_radio_frequency_hz());
  step=uint32_t((delta*4294967296LL+(delta<0?-24000:24000))/48000);
  order=qOrder;
  initGain();
  rc=esp_wifi_get_promiscuous_filter(&savedFilter);
  if(rc!=ESP_OK){c5_radio_idle();return rc;}
  wifi_promiscuous_filter_t quiet={};
  rc=esp_wifi_set_promiscuous_filter(&quiet);
  if(rc!=ESP_OK){c5_radio_idle();return rc;}
  old0=REG_READ(ctrl0);old1=REG_READ(ctrl1);
  owned=true;
  control(old1&~2u);
  esp_rom_delay_us(1);
  control(old1&~3u);
  REG_WRITE(ctrl0,(old0&~0x0c000000u)|0x04000000u);
  arm=(old1&~0x0019ffffu)|0x00100001u|((window-1u)<<2);
  control(arm);
  return ESP_OK;
}

// An ordinary noinline function keeps the whole loop in its IRAM section.
// The callback may be an IRAM function or a noncapturing IRAM lambda.
static void IRAM_ATTR __attribute__((noinline,optimize("O3"))) rx_run(bool (*sample)(int,int)){
  if(!owned || !sample){rx_stats.fault=1;return;}
  int i=0,q=0,lastI=0,lastQ=0;
  int dcI=0,dcQ=0;
  bool pending=false;
  uint32_t ps;
  asm volatile("csrrci %0,mstatus,8":"=r"(ps)::"memory");
  uint32_t deadline=esp_cpu_get_cycle_count()+period;
  for(;;){
    uint32_t now;
    do{now=esp_cpu_get_cycle_count();}while(int32_t(now-deadline)<0);
    const unsigned lag=now-deadline;
    if(lag>rx_stats.peak)rx_stats.peak=lag;
    if(lag>=32)++rx_stats.late;
    if(lag>=period){rx_stats.fault=2;break;}
    deadline+=period;
    control(arm|2u);
    // Process the preceding complete window during hardware integration.
    if(pending){
      ++rx_stats.samples;
      if(!sample(i,q))break;
    }
    while(!(REG_READ(statusReg)&done)){
      if(esp_cpu_get_cycle_count()-now>=period){
        ++rx_stats.timeout;rx_stats.fault=3;break;
      }
    }
    if(rx_stats.fault)break;
    const int a=int32_t(REG_READ(iSum))>>shift;
    const int b=int32_t(REG_READ(qSum))>>shift;
    control(arm);
    if(REG_READ(statusReg)&done)++rx_stats.stale;
    if(a!=lastI || b!=lastQ)++rx_stats.active;
    lastI=a;lastQ=b;
    // Remove only the receiver's LO leakage before the DSP derotation.
    // At nominal tuning both channels are 12 kHz from DC after sampling.
    dcI+=a-(dcI>>9);
    dcQ+=b-(dcQ>>9);
    i=a-(dcI>>9);
    q=(b-(dcQ>>9))*order;
    // The previous sample is delivered on the next trigger. The hardware
    // accumulator is lowered here, leaving the idle interval for settling.
    observeGain(a,b,i,q);
    pending=true;
    const uint32_t elapsed=esp_cpu_get_cycle_count()-now;
    if(elapsed>rx_stats.cycles)rx_stats.cycles=elapsed;
  }
  control(arm);
  asm volatile("csrw mstatus,%0"::"r"(ps):"memory");
}
} // namespace est
