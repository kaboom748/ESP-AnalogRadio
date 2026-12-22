// SPDX-License-Identifier: GPL-3.0-or-later
// Classic ESP32 ISB receiver. Register setup follows V16 e32_rx.c.
// Gated 80 MS/s signed IQ sums at 48 kcomplex/s.
// Include once, in the same translation unit as the streaming service.
#pragma once
#include <stdint.h>
#include "e32_radio.h"
#include "arduino_runtime.h"
#include "esp_cpu.h"
#include "esp_wifi.h"
#include "esp_rom_sys.h"
#include "soc/soc.h"
#include "soc/dport_access.h"

#if !CONFIG_IDF_TARGET_ESP32 || CONFIG_PM_ENABLE || F_CPU != 240000000L
#error "ISB requires ESP32 at a fixed 240 MHz"
#endif

namespace est {
constexpr unsigned maxGainIndex=127u;
constexpr uint32_t period=240000000u/48000u;
constexpr uint32_t ctrl0=0x3ff46060u, ctrl1=0x3ff4607cu;
constexpr uint32_t iSum=0x3ff460dcu, qSum=0x3ff460e0u;
constexpr uint32_t statusReg=ctrl1, done=1u<<31, ctrlStatus=done;
constexpr uint32_t adcCtrl=0x3ff460a0u, adcForce=3u<<8;
static uint32_t savedAdc;
struct EstStats {
  uint32_t fault, late, peak, samples, cycles, timeout, gain, active, stale;
  uint32_t updates, gainMin, gainMax, inputPeak;
  uint32_t window,retries;
};
static EstStats rx_stats;
// V16 gain rows are selected with the hardware force bit held high.
// Use the chip's own ceiling. No board calibration or retained gain is needed.
struct GainState {
  unsigned ceiling,count,peak,hot,rails,weak;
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
static inline __attribute__((always_inline)) void observeGain(int a,int b,int i,int q){
  // Raw Q4 for rail detection, DC-removed IQ for the ordinary gain loop.
  unsigned x=unsigned(a<0?-a:a),y=unsigned(b<0?-b:b);
  unsigned raw=x>y?x:y;
  if(raw>rx_stats.inputPeak)rx_stats.inputPeak=raw;
  if(!ag.automatic)return;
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
  if(unsigned(target)==rx_stats.gain || !e32_radio_rx_gain_update(unsigned(target)))return;
  unsigned row=e32_radio_rx_gain_index();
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
  // SDK IPC parks the peer before any unguarded DPORT read.
  return e32_stream_enter();
}
static inline __attribute__((always_inline)) void leave(uint32_t ps) {
  e32_stream_leave(ps);
}
static inline __attribute__((always_inline)) uint32_t readHot(uint32_t addr) {
  return _DPORT_REG_READ(addr);
}
static inline uint32_t rx_step(){return step;}
static void rx_stop(){
  if(!owned)return;
  control(arm);
  esp_rom_delay_us(1);
  control(arm&~1u);
  REG_WRITE(ctrl0,old0);
  control(old1);
  REG_WRITE(adcCtrl,(DPORT_REG_READ(adcCtrl)&~adcForce)|savedAdc);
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
    arm=(old1&~(ctrlStatus|0x0019ffffu))|0x00100001u|((n-1u)<<2);
    control(arm&~1u);
    control(arm);
    bool ok=((readHot(ctrl1)^arm)&0x0001ffffu)==0;
    for(unsigned trial=0;ok && trial<3;++trial){
      uint32_t start=esp_cpu_get_cycle_count();
      while(readHot(statusReg)&done){
        if(esp_cpu_get_cycle_count()-start>=period){ok=false;break;}
      }
      if(!ok)break;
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
  // Derotate using the actual programmed LO, including PLL quantization.
  // Reconstruct its exact 1/1024 MHz code from the integer-Hz readback.
  const int64_t pll=(int64_t(e32_radio_frequency_hz())*1024+500000)/1000000;
  const int64_t delta=(int64_t(hz)+fine)*1024-pll*1000000;
  step=uint32_t((delta*4194304LL+(delta<0?-24000:24000))/48000);
  order=qOrder;
  initGain();
  rc=esp_wifi_get_promiscuous_filter(&savedFilter);
  if(rc!=ESP_OK){e32_radio_idle();return rc;}
  wifi_promiscuous_filter_t quiet={};
  rc=esp_wifi_set_promiscuous_filter(&quiet);
  if(rc!=ESP_OK){e32_radio_idle();return rc;}
  old0=DPORT_REG_READ(ctrl0);old1=DPORT_REG_READ(ctrl1);
  const uint32_t adc=DPORT_REG_READ(adcCtrl);
  savedAdc=adc&adcForce;
  REG_WRITE(adcCtrl,adc|adcForce);
  asm volatile("memw" ::: "memory");
  esp_rom_delay_us(2);
  owned=true;
  control(old1&~(ctrlStatus|2u));
  esp_rom_delay_us(1);
  control(old1&~(ctrlStatus|3u));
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
    observeGain(a,b,i,q);
    pending=true;
    const uint32_t elapsed=esp_cpu_get_cycle_count()-now;
    if(elapsed>rx_stats.cycles)rx_stats.cycles=elapsed;
  }
  control(arm);
  leave(ps);
}
} // namespace est
