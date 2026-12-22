// SPDX-License-Identifier: GPL-3.0-or-later
// ESP32-S3 dual AM receiver. FE control and scaling follow the S3 FM port
// (Arduino-ESP32 3.3.12, rom_dc_iq_est). Gated IQ sums at 48 kcomplex/s.
// Include once, in the same translation unit as the streaming service.
#pragma once
#include <stdint.h>
#include "e32_radio.h"
#include "arduino_runtime.h"
#include "esp_cpu.h"
#include "esp_wifi.h"
#include "esp_rom_sys.h"
#include "soc/soc.h"
#include "soc/fe_reg.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || DR_REG_FE_BASE != 0x60006000u || CONFIG_PM_ENABLE || F_CPU != 240000000L
#error "dual AM requires ESP32-S3 at a fixed 240 MHz"
#endif

namespace est {
constexpr unsigned maxGainIndex=82u;
constexpr uint32_t period=240000000u/48000u;
constexpr uint32_t ctrl0=DR_REG_FE_BASE+0x140u, ctrl1=DR_REG_FE_BASE+0x144u;
constexpr uint32_t iSum=DR_REG_FE_BASE+0x15cu, qSum=DR_REG_FE_BASE+0x160u;
constexpr uint32_t powerSum=DR_REG_FE_BASE+0x164u;
// DONE lives in a separate read-only status register. CTL1 bit 16
// belongs to the sample count on S3 and must never be polled as DONE.
constexpr uint32_t statusReg=DR_REG_FE_BASE+0x174u, done=1u<<16;
constexpr uint32_t powerMask=FE_IQ_EST_FORCE_PU_M|FE_IQ_EST_FORCE_PD_M;
static uint32_t savedPower;
struct EstStats {
  uint32_t fault, late, peak, samples, cycles, timeout, gain, active, stale;
  uint32_t updates, gainMin, gainMax, inputPeak;
  uint32_t window,retries;
};
static EstStats rx_stats;
// V16 gain rows are selected with the hardware force bit held high.
// Use the chip's own ceiling. No board calibration or retained gain is needed.
struct GainState {
  unsigned ceiling,count,peak,hot,rails,weak,settling;
  bool automatic,locked;
  uint16_t scale[maxGainIndex + 1]; // inverse relative row amplitude, Q10
};
static GainState ag;
static void initGain(){
  ag={};
  ag.automatic=e32_radio_rx_gain_automatic();
  ag.ceiling=e32_radio_rx_gain_maximum();
  rx_stats.gain=rx_stats.gainMin=rx_stats.gainMax=e32_radio_rx_gain_index();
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
static inline __attribute__((always_inline)) void observeGain(int a,int b,int i,int q,uint32_t powerQ8){
  // A blocker can cancel in a signed sum. Use the S3 broadband power
  // measurement as an additional guard against analog saturation.
  unsigned x=unsigned(a<0?-a:a),y=unsigned(b<0?-b:b);
  unsigned raw=x>y?x:y;
  if(raw>rx_stats.inputPeak)rx_stats.inputPeak=raw;
  if(!ag.automatic)return;
  if(ag.settling){--ag.settling;return;}
  ag.rails=(raw>=8100u || powerQ8>=8100u*8100u)?ag.rails+1u:0u;
  x=unsigned(i<0?-i:i);y=unsigned(q<0?-q:q);
  unsigned peak=x>y?x:y;
  if(peak>ag.peak)ag.peak=peak;
  if(peak>=2048u || powerQ8>4096u*4096u)++ag.hot;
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
  if(unsigned(target)==rx_stats.gain || !e32_radio_rx_gain_update(unsigned(target)))return;
  unsigned row=e32_radio_rx_gain_index();
  ag.settling=2u;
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
  asm volatile("memw" ::: "memory");
}
static inline __attribute__((always_inline)) uint32_t enter() {
  return e32_stream_enter();
}
static inline __attribute__((always_inline)) void leave(uint32_t ps) {
  e32_stream_leave(ps);
}
static inline __attribute__((always_inline)) uint32_t readHot(uint32_t addr) {
  return REG_READ(addr);
}
static inline uint32_t rx_step(){return step;}
static void rx_stop(){
  if(!owned)return;
  control(arm);
  esp_rom_delay_us(1);
  control(arm&~1u);
  REG_WRITE(ctrl0,old0);
  control(old1);
  REG_WRITE(FE_GEN_CTRL,(REG_READ(FE_GEN_CTRL)&~powerMask)|savedPower);
  asm volatile("memw" ::: "memory");
  owned=false;
  (void)esp_wifi_set_promiscuous_filter(&savedFilter);
  e32_radio_idle();
}

// Confirm trigger, window length readback, DONE and clear on this chip.
// A failed long integration retries the next smaller power of two only
// during startup. Never switch decimation in the middle of a stream.
static bool IRAM_ATTR __attribute__((noinline)) probe(){
  const uint32_t ps=enter();
  bool ready=false;
  for(unsigned n=512;n>=64;n>>=1){
    arm=(old1&~0x0019ffffu)|0x00100001u|((n-1u)<<2);
    control(arm&~1u);
    control(arm);
    bool ok=((readHot(ctrl1)^arm)&0x0001ffffu)==0;
    for(unsigned trial=0;ok && trial<=3;++trial){
      uint32_t start=esp_cpu_get_cycle_count();
      while(readHot(statusReg)&done){
        if(esp_cpu_get_cycle_count()-start>=period){ok=false;break;}
      }
      if(!ok || trial==3)break; // confirm low also after the final trigger
      start=esp_cpu_get_cycle_count();
      control(arm|2u);
      while(!(readHot(statusReg)&done)){
        if(esp_cpu_get_cycle_count()-start>=period){ok=false;break;}
      }
      control(arm);
    }
    if(ok){
      rx_stats.window=n;
      ready=true;
      break;
    }
    ++rx_stats.retries;
  }
  leave(ps);
  return ready;
}

static esp_err_t rx_start(uint64_t hz,int32_t fine,int gain=-1,int qOrder=1){
  rx_stop();
  rx_stats={};
  if(hz<2401000000ULL || hz>2482500000ULL ||
     fine< -50000 || fine>50000 || gain< -1 || gain>int(maxGainIndex) ||
     (qOrder!=1 && qOrder!=-1))return ESP_ERR_INVALID_ARG;
  // Centre the LO between the two carriers. Above +38 kHz fine tuning
  // use the opposite quarter-rate IF to stay within the ±50 kHz trim.
  const int intermediate=(fine>38000)?12000:-12000;
  e32_radio_set_rx_gain(gain);
  esp_err_t rc=e32_radio_receive(uint32_t(hz),fine-intermediate);
  if(rc!=ESP_OK)return rc;
  // The integer-kHz synthesizer can leave up to 500 Hz of residual IF.
  // Calculate the signed Q32 phase increment from its real setting in Hz.
  const int64_t delta=int64_t(hz)+fine-int64_t(e32_radio_frequency_hz());
  step=uint32_t((delta*4294967296LL+(delta<0?-24000:24000))/48000);
  order=qOrder;
  initGain();
  rc=esp_wifi_get_promiscuous_filter(&savedFilter);
  if(rc!=ESP_OK){e32_radio_idle();return rc;}
  wifi_promiscuous_filter_t quiet={};
  rc=esp_wifi_set_promiscuous_filter(&quiet);
  if(rc!=ESP_OK){e32_radio_idle();return rc;}
  const uint32_t fe=REG_READ(FE_GEN_CTRL);
  savedPower=fe&powerMask;
  REG_WRITE(FE_GEN_CTRL,(fe&~powerMask)|FE_IQ_EST_FORCE_PU);
  asm volatile("memw" ::: "memory");
  esp_rom_delay_us(2);
  old0=REG_READ(ctrl0);old1=REG_READ(ctrl1);
  owned=true;
  control(old1&~2u);
  esp_rom_delay_us(1);
  control(old1&~3u);
  REG_WRITE(ctrl0,(old0&~0x0c000000u)|0x04000000u);
  if(!probe()){rx_stop();return ESP_ERR_TIMEOUT;}
  return ESP_OK;
}

static inline __attribute__((always_inline)) int scaled(uint32_t sum,unsigned shift){
  // Signed Q6 sum to Q4 average. Limit abnormal register readings before
  // the DC estimator and complex multiply, as in the V16 front end.
  const int v=int32_t(sum)>>shift;
  return v>15000?15000:v< -15000?-15000:v;
}

// An ordinary noinline function keeps the whole loop in its IRAM section.
// The callback may be an IRAM function or a noncapturing IRAM lambda.
static void IRAM_ATTR __attribute__((noinline,optimize("O3"))) rx_run(bool (*sample)(int,int)){
  if(!owned || !sample){rx_stats.fault=1;return;}
  int i=0,q=0,lastI=0,lastQ=0;
  int dcI=0,dcQ=0;
  bool pending=false;
  const unsigned shift=__builtin_ctz(rx_stats.window)+2u;
  // S3 window power is sum(I² + Q²)/8. Scale to Q8 at the chosen window.
  const unsigned powerShift=13u-shift;
  const uint32_t ps=enter();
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
    while(!(readHot(statusReg)&done)){
      if(esp_cpu_get_cycle_count()-now>=period){
        ++rx_stats.timeout;rx_stats.fault=3;break;
      }
    }
    if(rx_stats.fault)break;
    const int a=scaled(readHot(iSum),shift);
    const int b=scaled(readHot(qSum),shift);
    const uint32_t power=readHot(powerSum);
    control(arm);
    if(readHot(statusReg)&done){
      ++rx_stats.stale;
      while(readHot(statusReg)&done){
        if(esp_cpu_get_cycle_count()-now>=period){
          ++rx_stats.timeout;rx_stats.fault=4;break;
        }
      }
      if(rx_stats.fault)break;
    }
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
    observeGain(a,b,i,q,power>(UINT32_MAX>>powerShift)?UINT32_MAX:power<<powerShift);
    pending=true;
    const uint32_t elapsed=esp_cpu_get_cycle_count()-now;
    if(elapsed>rx_stats.cycles)rx_stats.cycles=elapsed;
  }
  control(arm);
  leave(ps);
}
} // namespace est
