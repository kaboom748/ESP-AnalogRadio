/*
  CB SSB HQ controller — ESP8266EX, Arduino ESP8266 3.1.2, 160 MHz.
  Derived from SSBReceiverHQ. UART0 1.5 Mbaud 8N1 carries V16 PCM12 mono
  PCMR at 40 kSa/s and credit-controlled PCMT at 36 kSa/s. During TX the same IQ
  acquisition measures the RF board's SSB pilots, and HSPI carries the
  audio and frequency trim to the RF board. Both modes take an IQ center
  in kHz. The receiver LO is nominally 24 kHz below that center.

  PCMR: 190 bytes, uint32 LE first 40 kSa/s mono sample index after the
  marker, uint16 LE signal level, then 120 packed signed PCM12 samples.
  PCMT: 170 bytes, uint32 LE first 36 kSa/s mono sample index after the
  marker and 108 packed signed PCM12 samples. No RDS data in either frame.
  A positive-frequency RF offset is positive complex baseband frequency.

  RX PHY tuning, PBUS gain and IQ estimator setup adapted from SP8ESA.
  https://github.com/SP8ESA/ESP8266_2.4GHz_SSB_TRX

  MIT License

  Copyright (c) 2026 SP8ESA

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all
  copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
  SOFTWARE.
*/

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <stdlib.h>
#include <string.h>
#include "src/pilot_tracker.h"
#include "src/ssb_rx_audio.h"
#include "src/tx_link.h"
extern "C" {
#include "user_interface.h"
void set_rf_freq_offset(int xtal, int mhz, int off);
extern uint8_t chip6_phy_init_ctrl[];
}

namespace {
constexpr uint32_t cpuHz=160000000, baud=1500000;
constexpr uint32_t iqRate=96000, outputRate=48000, lowIfHz=iqRate/4;
static_assert(iqRate==2*outputRate,"The IQ output decimator is fixed at 2:1");
constexpr uint32_t period=cpuHz/iqRate, remainder=cpuHz%iqRate;
constexpr uint32_t iqCtrl=0x6000057Cu, iqSumI=0x600005DCu, iqSumQ=0x600005E0u;
constexpr uint32_t iqMask=0xFFFA0001u, iqDone=0x80000000u, pbusCmd=0x60000594u;
constexpr uint8_t frameCount=8, samplesPerFrame=120;
constexpr uint16_t frameSize=10+3*samplesPerFrame/2;
static_assert(frameSize%2==0,"UART writes must stay aligned");
constexpr int16_t invalidIq=-512;
constexpr int32_t iqFullScale=511;
constexpr int64_t ssbCarrierHz=2442312500LL;
constexpr int32_t pilotMidpointHz=6000;
constexpr int32_t maxTrimMilliHz=38000000;
constexpr int32_t maxRxRefHz=100000;
constexpr int32_t relativeTrimRangeMilliHz=1500000;
constexpr int32_t calibratedCaptureMilliHz=5000000;
constexpr int32_t calibratedAcquisitionStepMilliHz=400000;
constexpr int32_t calibratedStepMilliHz=35000;
constexpr int32_t monitorCenterLimitMilliHz=37000000;
constexpr int32_t monitorBandWidthMilliHz=24000000;
constexpr int32_t handoffThresholdMilliHz=12200000;
constexpr int32_t handoffPassbandMilliHz=12800000;
constexpr uint32_t bandDwellSamples=outputRate*9/10;
constexpr uint32_t bandRecoverySamples=outputRate*7/20;
constexpr uint32_t trackingHoldSamples=outputRate/2;

// The 35-tap half-band filter has about 69 dB rejection above 31 kHz.
constexpr int16_t channelTaps[]={5151,-1553,759,-395,197,-89,34,-9,1};
constexpr uint8_t channelHalf=17;
constexpr uint8_t filterLength=2*channelHalf+1;
// The shorter TX monitor filter leaves time for UART and SPI deadlines.
constexpr int16_t monitorTaps[]={5118,-1468,642,-273,94,-17};
constexpr uint8_t monitorHalf=11;
constexpr uint8_t monitorLength=2*monitorHalf+1;

struct Stats {
  uint32_t captured, skipped, timeouts, samples, sent, invalid, queueDrops, maxLate;
  uint32_t peakIq, clippedIq, clippedAdc;
};
struct Queue {
  uint8_t head, tail, fill;
  bool reserved;
  uint16_t sentBytes;
  uint32_t index;
};

uint8_t frames[frameCount][frameSize];
int32_t historyI[128], historyQ[128];
bool phyReady=false;
int gainRf=0, gainVga=0, monitorGainRf=0, monitorGainVga=0;
PilotTracker pilot;
SsbRxAudio rxAudio;
PilotTracker::Diagnostics monitorStats[3];
int32_t targetPilotMilliHz, txTrimMilliHz, txReferenceTrimMilliHz, rxRefMilliHz, lastErrorMilliHz;
uint32_t acceptedPilot, lastCorrection, monitorBandStart, monitorEpoch;
uint32_t monitorSamples, monitorInvalid;
int8_t monitorBand, homeMonitorBand;
bool pilotLocked, sawPilot, monitorStarted, monitorLsb, rxRefCalibrated, txSeedConfigured;
enum class TxAfcMode : uint8_t { Auto, Hold, Track };
TxAfcMode txAfcMode=TxAfcMode::Hold;
bool trackTransmission;

static inline __attribute__((always_inline)) uint32_t cycles() {
  uint32_t result;
  asm volatile("rsr %0, ccount" : "=a"(result));
  return result;
}

static inline __attribute__((always_inline)) uint32_t rd(uint32_t address) {
  return *reinterpret_cast<volatile uint32_t*>(address);
}

static inline __attribute__((always_inline)) void wr(uint32_t address,uint32_t value) {
  *reinterpret_cast<volatile uint32_t*>(address)=value;
}

static inline __attribute__((always_inline)) void pushOutput(
    Queue& queue,Stats& stats,int16_t i,int16_t q) {
  const bool valid=i!=invalidIq && q!=invalidIq;
  stats.invalid+=!valid;
  int16_t sample;
  if (!rxAudio.sample(i,q,valid,sample)) return;
  const uint8_t next=(queue.head+1)&(frameCount-1);
  uint8_t* frame=frames[queue.head];
  if (!queue.fill) {
    queue.reserved=next!=queue.tail;
    if (queue.reserved) {
      frame[0]='P'; frame[1]='C'; frame[2]='M'; frame[3]='R';
      for (unsigned byte=0;byte<4;++byte) frame[4+byte]=queue.index>>(8*byte);
      const unsigned signal=rxAudio.signal();
      frame[8]=signal;
      frame[9]=signal>>8;
    }
  }
  if (queue.reserved) {
    const uint16_t packed=uint16_t(sample)&0xfffu;
    uint8_t* data=frame+10+(queue.fill/2)*3;
    if (queue.fill&1u) {
      data[1]|=packed<<4;
      data[2]=packed>>4;
    } else {
      data[0]=packed;
      data[1]=packed>>8;
    }
  }
  ++queue.index;
  if (++queue.fill==samplesPerFrame) {
    if (queue.reserved) queue.head=next;
    else stats.queueDrops+=samplesPerFrame;
    queue.fill=0;
  }
}

static inline __attribute__((always_inline)) void pumpUart(Queue& queue,Stats& stats) {
  if (queue.tail==queue.head || ((USS(0)>>USTXC)&0xff)>=118) return;
  // At 40 kSa/s, PCMR needs 63.33 kB/s including the frame headers.
  const uint8_t* data=frames[queue.tail]+queue.sentBytes;
  USF(0)=data[0]; USF(0)=data[1];
  queue.sentBytes+=2;
  if (queue.sentBytes==frameSize) {
    queue.sentBytes=0;
    queue.tail=(queue.tail+1)&(frameCount-1);
    stats.sent+=samplesPerFrame;
  }
}

static inline __attribute__((always_inline)) void pushIq(
    uint8_t& pos,uint8_t& available,int32_t i,int32_t q) {
  pos=(pos+1)&63;
  historyI[pos]=historyI[pos+64]=i;
  historyQ[pos]=historyQ[pos+64]=q;
  if (available<filterLength) ++available;
}

static uint32_t tune(uint32_t khz) {
  const uint8_t channel=constrain((static_cast<int32_t>(khz)-2407000+2500)/5000,1,13);
  const int mhz=2407+5*channel;
  const int32_t delta=static_cast<int32_t>(khz)-mhz*1000;
  const int32_t off=(delta*1024+(delta<0?-500:500))/1000;
  if (!wifi_set_channel(channel)) return 0;
  delay(40);
  if (wifi_get_channel()!=channel) return 0;
  set_rf_freq_offset(chip6_phy_init_ctrl[1],mhz,off);
  return mhz*1000000LL+off*1000000LL/1024;
}

static constexpr int32_t referenceCoarseKHz(int32_t mHz) {
  return (mHz+(mHz<0?-500000:500000))/1000000;
}
static_assert(referenceCoarseKHz(39231000)==39 && referenceCoarseKHz(-39231000)==-39,
              "Signed receiver clock correction must move the analog LO");

static uint32_t tuneCalibrated(uint32_t khz,int32_t fineMilliHz=0) {
  const int32_t rfKHz=static_cast<int32_t>(khz)+referenceCoarseKHz(rxRefMilliHz+fineMilliHz);
  if (rfKHz<2400000 || rfKHz>2483500) return 0;
  return tune(rfKHz-lowIfHz/1000);
}

static bool startPhy() {
  WiFi.persistent(false);
  if (!WiFi.mode(WIFI_STA)) return false;
  wifi_station_set_auto_connect(0);
  wifi_station_set_reconnect_policy(false);
  wifi_station_disconnect();
  if (!wifi_set_sleep_type(NONE_SLEEP_T)) return false;
  delay(100);
  return true;
}

static void setReceiveGain(int rf,int vga) {
  using Call=void(*)(void);
  if (rf<0) {
    if (rd(pbusCmd)&1u) reinterpret_cast<Call>(0x40007648u)();
    return;
  }
  using Read=uint32_t(*)(uint32_t,uint32_t);
  using Force=void(*)(uint32_t,uint32_t,uint32_t);
  static const uint8_t rfTable[]={0x00,0x40,0x60,0x70,0x78,0x7c,0x7f};
  reinterpret_cast<Call>(0x4000737cu)();
  const auto read=reinterpret_cast<Read>(0x400074d8u);
  const auto force=reinterpret_cast<Force>(0x4000747cu);
  force(3,1,rfTable[rf]);
  force(3,2,(read(3,2)&0x1c7u)|(static_cast<uint32_t>(vga)<<3));
}

static inline __attribute__((always_inline)) int8_t nearestMonitorBand(int32_t frequency) {
  if (frequency > monitorBandWidthMilliHz/2) return 1;
  if (frequency < -monitorBandWidthMilliHz/2) return -1;
  return 0;
}

static void IRAM_ATTR switchMonitorBand(int8_t band,uint32_t index) {
  monitorBand=band;
  monitorBandStart=index;
  ++monitorEpoch;
  pilotLocked=false;
  pilot.reset(targetPilotMilliHz-band*monitorBandWidthMilliHz,monitorLsb,monitorStats[band+1],
              rxRefCalibrated && txSeedConfigured?calibratedCaptureMilliHz:0);
  TxLink::correction(lastErrorMilliHz,txTrimMilliHz,false);
}

static void IRAM_ATTR trackTx(uint32_t index,int16_t i,int16_t q) {
  if (!trackTransmission) return;
  if (!monitorStarted) {
    if ((index&15u) || !TxLink::playing()) return;
    monitorStarted=true;
    switchMonitorBand(homeMonitorBand,index);
    return;
  }
  const bool valid=i>-iqFullScale && i<iqFullScale && q>-iqFullScale && q<iqFullScale;
  ++monitorSamples;
  monitorInvalid+=!valid;
  pilot.sample(i,q,index,valid);
  if (index&15u) return;
  int32_t shifted;
  if (pilot.estimate(shifted)) {
    const int32_t observed=shifted+monitorBand*monitorBandWidthMilliHz;
    if (!rxRefCalibrated && !sawPilot) {
      // An independent receiver crystal provides a drift reference. Its
      // nominal tuning does not establish the absolute TX frequency.
      targetPilotMilliHz=observed;
      homeMonitorBand=nearestMonitorBand(observed);
    }
    const int32_t error=observed-targetPilotMilliHz;
    // An estimate that calls for a trim outside the actuator range may be
    // an unrelated signal. Leave the correction held and keep searching.
    if (abs(txTrimMilliHz-error)<=maxTrimMilliHz+1000000) {
      acceptedPilot=index;
      lastErrorMilliHz=error;
      int32_t predicted=observed;
      // Wait longer than the buffered audio path before applying another
      // correction. Near lock the gain is deliberately lower.
      if (!sawPilot || index-lastCorrection>=outputRate/5) {
        const bool calibrated=rxRefCalibrated && txSeedConfigured;
        const int32_t limit=calibrated?
            (abs(error)>500000?calibratedAcquisitionStepMilliHz:calibratedStepMilliHz):
            !sawPilot?10000000:abs(error)>6000000?4500000:1200000;
        const int32_t step=constrain(error/(abs(error)>6000000?2:4),-limit,limit);
        const int32_t previousTrim=txTrimMilliHz;
        if (abs(error)>6000) {
          const bool boundTrim=!rxRefCalibrated || txSeedConfigured;
          const int32_t range=calibrated?calibratedCaptureMilliHz:relativeTrimRangeMilliHz;
          const int32_t lower=!boundTrim?-maxTrimMilliHz:
              max(-maxTrimMilliHz,txReferenceTrimMilliHz-range);
          const int32_t upper=!boundTrim?maxTrimMilliHz:
              min(maxTrimMilliHz,txReferenceTrimMilliHz+range);
          txTrimMilliHz=constrain(txTrimMilliHz-step,lower,upper);
        }
        predicted+=txTrimMilliHz-previousTrim;
        lastCorrection=index;
      }
      sawPilot=pilotLocked=true;

      // Hand off only where both bands can observe the actual and predicted
      // pilot. The inner threshold prevents switching repeatedly at the seam.
      const int32_t homeShift=homeMonitorBand*monitorBandWidthMilliHz;
      const int8_t newBand=abs(observed-homeShift)<handoffThresholdMilliHz &&
          abs(predicted-homeShift)<handoffThresholdMilliHz ? homeMonitorBand :
          nearestMonitorBand(predicted);
      const int32_t newShift=newBand*monitorBandWidthMilliHz;
      if (newBand!=monitorBand && abs(observed-newShift)<handoffPassbandMilliHz &&
          abs(predicted-newShift)<handoffPassbandMilliHz &&
          (newBand==homeMonitorBand || abs(shifted)>handoffThresholdMilliHz)) {
        switchMonitorBand(newBand,index);
      } else {
        TxLink::correction(error,txTrimMilliHz,true);
      }
      return;
    }
  }
  if (pilotLocked && index-acceptedPilot>trackingHoldSamples) {
    pilotLocked=false;
    monitorBandStart=index;
    TxLink::correction(lastErrorMilliHz,txTrimMilliHz,false);
  }
  // A large RF trim can cross an FFT window while it slews. Allow enough
  // time for two new clean pilot observations before leaving this band.
  const uint32_t dwell=bandDwellSamples+(sawPilot?bandRecoverySamples:0u);
  if (!pilotLocked && !(rxRefCalibrated && txSeedConfigured) && index-monitorBandStart>=dwell) {
    const int8_t nextBand=monitorBand==0?-1:monitorBand==-1?1:0;
    switchMonitorBand(nextBand,index);
  }
}

template<bool Tx>
static inline __attribute__((always_inline)) void routeOutput(
    Queue& queue,Stats& stats,uint32_t index,int16_t i,int16_t q) {
  if (Tx) trackTx(index,i,q);
  else pushOutput(queue,stats,i,q);
}

template<bool Tx>
static void IRAM_ATTR runReceiver(Stats& stats) {
  uint32_t deadline=cycles()+160, fraction=0, sampleIndex=0, priorIndex=0;
  uint32_t maxLate=0, watchdog=0;
  int32_t peak=0;
  uint8_t phase=0, priorPhase=0, pos=0, historyCount=0;
  bool haveSlot=false, captured=false, previousOutput=false, badPair=false;
  int32_t i=0,q=0,holdI=0,holdQ=0;
  int32_t iqDcI=0,iqDcQ=0;
  uint32_t mixedEpoch=monitorEpoch;
  uint8_t phaseMultiplier=uint8_t(1+monitorBand);
  Queue queue={};

  wr(iqCtrl,rd(iqCtrl)|1u);
  // Average 256 ADC points (6.4 us); the capture overlaps CPU processing.
  const uint32_t estimator=(rd(iqCtrl)&(iqMask&~iqDone))|(255u<<2)|1u;

  while (Tx ? TxLink::active() : !((USS(0)>>USRXC)&0xff)) {
    while (static_cast<int32_t>(cycles()-deadline)<0) {}
    const uint32_t now=cycles();
    if (Tx && mixedEpoch!=monitorEpoch) {
      mixedEpoch=monitorEpoch;
      phaseMultiplier=uint8_t(1+monitorBand);
      pos=historyCount=0;
      haveSlot=previousOutput=false;
      holdI=holdQ=iqDcI=iqDcQ=0;
    }
    if (now-deadline>period/3) {
      if (haveSlot) pushIq(pos,historyCount,holdI,holdQ);
      if (previousOutput) {
        routeOutput<Tx>(queue,stats,priorIndex,invalidIq,invalidIq);
        previousOutput=false;
      }
      do {
        ++stats.skipped;
        pushIq(pos,historyCount,holdI,holdQ);
        phase=(phase+1)&3;
        if (!(phase&1)) routeOutput<Tx>(queue,stats,sampleIndex++,invalidIq,invalidIq);
        deadline+=period;
        fraction+=remainder;
        if (fraction>=iqRate) { fraction-=iqRate; ++deadline; }
      } while (static_cast<int32_t>(now-deadline)>=0);
      if (Tx) TxLink::service(now);
      haveSlot=false;
      badPair=true;
      continue;
    }
    const uint32_t late=now-deadline;
    if (late>maxLate) maxLate=late;
    wr(iqCtrl,estimator|2u);

    if (haveSlot) {
      if (!previousOutput) badPair=false;
      if (captured) {
        // Remove receiver I/Q offsets before quarter-rate low-IF translation.
        iqDcI+=(i*4096-iqDcI)>>10;
        iqDcQ+=(q*4096-iqDcQ)>>10;
        const int32_t ci=i-(iqDcI>>12), cq=q-(iqDcQ>>12);
        // Quarter-cycle monitor translation adds 0 or ±24 kHz on top of
        // the low-IF mixer. Only a sign or I/Q exchange is needed.
        switch (Tx ? (priorPhase*phaseMultiplier)&3u : priorPhase) {
          case 0: holdI=ci; holdQ=cq; break;
          case 1: holdI=cq; holdQ=-ci; break;
          case 2: holdI=-ci; holdQ=-cq; break;
          default: holdI=-cq; holdQ=ci; break;
        }
      } else {
        badPair=true;
      }
      pushIq(pos,historyCount,holdI,holdQ);
      if (previousOutput) {
        int16_t outputI=invalidIq, outputQ=invalidIq;
        if (!badPair && historyCount>=(Tx?monitorLength:filterLength)) {
          const int32_t* newestI=&historyI[pos+64];
          const int32_t* newestQ=&historyQ[pos+64];
          int32_t fi=0,fq=0;
          if (Tx) {
            const int32_t* centerI=newestI-monitorHalf;
            const int32_t* centerQ=newestQ-monitorHalf;
            fi=8192*(*centerI);
            fq=8192*(*centerQ);
            for (int tap=0;tap<6;++tap) {
              const int offset=2*tap+1;
              const int32_t k=monitorTaps[tap];
              fi+=k*(centerI[offset]+centerI[-offset]);
              fq+=k*(centerQ[offset]+centerQ[-offset]);
            }
          } else {
            const int32_t* centerI=newestI-channelHalf;
            const int32_t* centerQ=newestQ-channelHalf;
            fi=8192*(*centerI);
            fq=8192*(*centerQ);
            for (unsigned tap=0;tap<sizeof(channelTaps)/sizeof(channelTaps[0]);++tap) {
              const int offset=2*tap+1;
              const int32_t k=channelTaps[tap];
              fi+=k*(centerI[offset]+centerI[-offset]);
              fq+=k*(centerQ[offset]+centerQ[-offset]);
            }
          }
          fi>>=14;
          fq>>=14;
          const int32_t scaledI=(fi+4-(fi<0))>>3;
          const int32_t scaledQ=(fq+4-(fq<0))>>3;
          const int32_t level=max(abs(scaledI),abs(scaledQ));
          peak=max(peak,level);
          if (level>iqFullScale) ++stats.clippedIq;
          outputI=constrain(scaledI,-iqFullScale,iqFullScale);
          outputQ=constrain(scaledQ,-iqFullScale,iqFullScale);
        }
        routeOutput<Tx>(queue,stats,priorIndex,outputI,outputQ);
      }
    }

    if (Tx) {
      TxLink::service(now);
      // A small late allowance still leaves room to start the next ADC slot
      // under its erasure threshold. Budget each DSP stage independently.
      TxLink::renderUntil(deadline+period+period/4);
    } else pumpUart(queue,stats);
    if (++watchdog==16384) {
      ESP.wdtFeed();
      watchdog=0;
    }
    while (!(rd(iqCtrl)&iqDone) && cycles()-now<period*3) {}
    captured=rd(iqCtrl)&iqDone;
    if (captured) {
      // Estimator sum has six fractional bits. A 256-point average after
      // shifting nine bits retains five fractional ADC bits.
      i=static_cast<int32_t>(rd(iqSumI))>>9;
      q=static_cast<int32_t>(rd(iqSumQ))>>9;
      if (i<-14000||i>14000||q<-14000||q>14000) {
        ++stats.clippedAdc;
        i=i<-14000?-14000:i>14000?14000:i;
        q=q<-14000?-14000:q>14000?14000:q;
      }
    } else {
      ++stats.timeouts;
    }
    wr(iqCtrl,estimator);
    haveSlot=true;
    priorPhase=phase;
    phase=(phase+1)&3;
    previousOutput=!(phase&1);
    if (previousOutput) priorIndex=sampleIndex++;
    deadline+=period;
    fraction+=remainder;
    if (fraction>=iqRate) { fraction-=iqRate; ++deadline; }
  }

  wr(iqCtrl,(rd(iqCtrl)&iqMask&~1u)|0x1000u);
  const uint32_t flush=cycles();
  while (queue.tail!=queue.head && cycles()-flush<cpuHz/20) pumpUart(queue,stats);
  stats.samples=Tx?sampleIndex:queue.index;
  stats.captured=sampleIndex*2+(phase&1)-stats.skipped-stats.timeouts;
  stats.maxLate=maxLate;
  stats.peakIq=peak;
}

static bool number(const char* text,unsigned long& value) {
  if (!text || !*text) return false;
  char* end=nullptr;
  value=strtoul(text,&end,10);
  return !*end;
}

static bool referenceHz(const char* text,int32_t& milliHz,int32_t limitHz) {
  const bool negative=*text=='-';
  if (negative || *text=='+') ++text;
  if (!*text) return false;
  int32_t hz=0;
  while (*text>='0' && *text<='9') {
    hz=10*hz+(*text++-'0');
    if (hz>limitHz) return false;
  }
  if (*text) return false;
  milliHz=hz*(negative?-1000:1000);
  return true;
}

static void reportMonitor(const Stats& stats,uint32_t lo,unsigned long width,unsigned pilotMask,
                          bool afcRequested) {
  Serial.printf("\nTXMON iq=%lu skipped_iq=%lu timeouts=%lu samples=%lu mon_samples=%lu invalid=%lu peak_iq=%lu clipped_iq=%lu clipped_adc=%lu max_late=%lu lo_hz=%lu target_mhz=%ld trim_mhz=%ld render_cycles=%lu bandwidth_hz=%lu pilot_mask=%u afc_requested=%u afc=%u\n",
                static_cast<unsigned long>(stats.captured),static_cast<unsigned long>(stats.skipped),
                static_cast<unsigned long>(stats.timeouts),static_cast<unsigned long>(stats.samples),
                static_cast<unsigned long>(monitorSamples),static_cast<unsigned long>(monitorInvalid),
                static_cast<unsigned long>(stats.peakIq),static_cast<unsigned long>(stats.clippedIq),
                static_cast<unsigned long>(stats.clippedAdc),static_cast<unsigned long>(stats.maxLate),
                static_cast<unsigned long>(lo),static_cast<long>(targetPilotMilliHz),
                static_cast<long>(txTrimMilliHz),static_cast<unsigned long>(TxLink::renderWorstCycles()),
                width,pilotMask,unsigned(afcRequested),unsigned(trackTransmission));
  const auto render=TxLink::renderTimes();
  const auto link=TxLink::linkStats();
  Serial.printf("TXMON LINK rendered=%lu filter=%lu polar=%lu accepted=%lu writes=%lu retries=%lu polls=%lu invalid_status=%lu stale_status=%lu empty=%lu queue_peak=%lu pending_peak=%lu fault_packet=%u\n",
                static_cast<unsigned long>(render.samples),static_cast<unsigned long>(render.filterPeak),
                static_cast<unsigned long>(render.polarPeak),static_cast<unsigned long>(link.acceptedSamples),
                static_cast<unsigned long>(link.audioWrites),static_cast<unsigned long>(link.retransmits),
                static_cast<unsigned long>(link.statusReads),static_cast<unsigned long>(link.invalidStatusReads),
                static_cast<unsigned long>(link.pendingPolls),static_cast<unsigned long>(link.emptyPolls),
                static_cast<unsigned long>(link.peakQueuedSamples),static_cast<unsigned long>(link.peakPendingCycles),
                unsigned(link.faultPacket));
  for (int band=-1;band<=1;++band) {
    const auto& b=monitorStats[band+1];
    Serial.printf("TXMON BAND band=%d visits=%lu gaps=%lu captured=%lu rejected=%lu searched=%lu distinct=%lu confirmed=%lu peak_power=%lu pilot_power=%lu pilot_mhz=%ld\n",
                  band,static_cast<unsigned long>(b.visits),static_cast<unsigned long>(b.gaps),
                  static_cast<unsigned long>(b.captured),static_cast<unsigned long>(b.rejected),
                  static_cast<unsigned long>(b.searched),static_cast<unsigned long>(b.distinct),
                  static_cast<unsigned long>(b.confirmed),static_cast<unsigned long>(b.peakPower),
                  static_cast<unsigned long>(b.pilotPower),static_cast<long>(b.pilotMilliHz));
  }
}

static void transmit() {
  const char* center=strtok(nullptr," \t");
  const char* side=strtok(nullptr," \t");
  const char* power=strtok(nullptr," \t");
  const char* widthText=strtok(nullptr," \t");
  const char* pilotText=strtok(nullptr," \t");
  const char* afcText=strtok(nullptr," \t");
  unsigned long khz,apwr,width=2800,pilotMask=3,afc=txAfcMode!=TxAfcMode::Hold;
  if (!side || (strcmp(side,"USB")!=0 && strcmp(side,"LSB")!=0) ||
      !number(power,apwr) || apwr>191 ||
      (widthText && (!number(widthText,width) || (width!=2800 && width!=12000))) ||
      (pilotText && (!number(pilotText,pilotMask) || pilotMask>3)) ||
      (afcText && (!number(afcText,afc) || afc>1)) ||
      strtok(nullptr," \t")) {
    Serial.println("TXERR COMMAND");
    return;
  }
  if (!number(center,khz) || khz<2400000 || khz>2483500 ||
      llabs(static_cast<int64_t>(khz)*1000-ssbCarrierHz)>37000) {
    Serial.println("TXERR FREQUENCY");
    return;
  }
  if (ESP.getCpuFreqMHz()!=160 || !phyReady) {
    Serial.println("TXERR PHY_OR_CPU160");
    return;
  }
  const bool lower=strcmp(side,"LSB")==0;
  trackTransmission=afc!=0 && pilotMask==3;
  const int32_t midpointHz=lower?-pilotMidpointHz:pilotMidpointHz;
  // Center the monitor between the two tones so both stay within its I/Q passband.
  const uint32_t lo=tuneCalibrated(khz,midpointHz*1000);
  if (!lo) {
    Serial.println("TXERR TUNE");
    return;
  }
  targetPilotMilliHz=(ssbCarrierHz+midpointHz-lo-lowIfHz)*1000LL+rxRefMilliHz;
  if (trackTransmission && abs(targetPilotMilliHz)>monitorCenterLimitMilliHz) {
    Serial.println("TXERR MONITOR_CENTER");
    return;
  }
  monitorLsb=lower;
  homeMonitorBand=nearestMonitorBand(targetPilotMilliHz);
  monitorBand=homeMonitorBand;
  monitorEpoch=monitorBandStart=0;
  monitorSamples=monitorInvalid=0;
  memset(monitorStats,0,sizeof(monitorStats));
  acceptedPilot=lastCorrection=0;
  lastErrorMilliHz=0;
  pilotLocked=sawPilot=monitorStarted=false;
  setReceiveGain(monitorGainRf,monitorGainVga);
  TxLink::begin(lower,apwr,width,pilotMask);
  TxLink::correction(0,txTrimMilliHz,false);
  Serial.flush();
  Stats stats={};
  const uint32_t ps=xt_rsil(15);
  runReceiver<true>(stats);
  xt_wsr_ps(ps);
  TxLink::close();
  Serial.flush();
  delay(10);
  while (Serial.available()) Serial.read();
  setReceiveGain(-1,0);
  reportMonitor(stats,lo,width,pilotMask,afc!=0);
  const char* error=TxLink::error();
  if (error) Serial.printf("\nTXERR %s\n",error);
  else Serial.print("\nTXDONE\n");
}

static void command(char* line) {
  char* verb=strtok(line," \t");
  if (!verb) return;
  if (strcmp(verb,"STATUS")==0) {
    Serial.printf("OK STATUS SsbHqController 3 %u %lu 2047\n",ESP.getCpuFreqMHz(),
                  static_cast<unsigned long>(baud));
    return;
  }
  if (strcmp(verb,"CAPS")==0) {
    Serial.print("OK CAPS PCM12\nOK PCM FLOW\n");
    return;
  }
  if (strcmp(verb,"STOP")==0) {
    Serial.println("OK STOP");
    return;
  }
  if (strcmp(verb,"TX")==0 || strcmp(verb,"TXFLOW")==0) {
    transmit();
    return;
  }
  if (strcmp(verb,"TXAFC")==0) {
    const char* mode=strtok(nullptr," \t");
    if (mode) {
      if (strtok(nullptr," \t")) {
        Serial.println("ERR TXAFC");
        return;
      }
      if (strcmp(mode,"AUTO")==0) txAfcMode=TxAfcMode::Auto;
      else if (strcmp(mode,"HOLD")==0) txAfcMode=TxAfcMode::Hold;
      else if (strcmp(mode,"TRACK")==0) txAfcMode=TxAfcMode::Track;
      else {
        Serial.println("ERR TXAFC");
        return;
      }
    }
    Serial.printf("OK TXAFC %s\n",txAfcMode==TxAfcMode::Hold?"HOLD":
                  txAfcMode==TxAfcMode::Track?"TRACK":"AUTO");
    return;
  }
  const bool txTrim=strcmp(verb,"TXTRIM")==0;
  if (txTrim || strcmp(verb,"RXREF")==0) {
    const char* text=strtok(nullptr," \t");
    const int32_t limit=txTrim?maxTrimMilliHz/1000:maxRxRefHz;
    const bool autoRef=!txTrim && text && strcmp(text,"AUTO")==0;
    int32_t next=0;
    if (text && ((!autoRef && !referenceHz(text,next,limit)) || strtok(nullptr," \t"))) {
      Serial.printf("ERR %s\n",verb);
      return;
    }
    if (text && txTrim) {
      txReferenceTrimMilliHz=txTrimMilliHz=next;
      txSeedConfigured=true;
    }
    else if (text) {
      rxRefMilliHz=next;
      rxRefCalibrated=!autoRef;
      // A new receiver calibration invalidates the previously learned trim.
      txTrimMilliHz=txReferenceTrimMilliHz;
    }
    if (!txTrim && !rxRefCalibrated) Serial.println("OK RXREF AUTO");
    else Serial.printf("OK %s %ld\n",verb,static_cast<long>((txTrim?txTrimMilliHz:rxRefMilliHz)/1000));
    return;
  }
  if (strcmp(verb,"MONITORGAIN")==0) {
    const char* rf=strtok(nullptr," \t");
    const char* vga=strtok(nullptr," \t");
    unsigned long r,v;
    if (!rf) {
      Serial.printf("OK MONITORGAIN %d %d\n",monitorGainRf,monitorGainVga);
    } else if (!number(rf,r) || !number(vga,v) || r>6 || v>7 || strtok(nullptr," \t")) {
      Serial.println("ERR MONITORGAIN");
    } else {
      monitorGainRf=r;
      monitorGainVga=v;
      Serial.printf("OK MONITORGAIN %d %d\n",monitorGainRf,monitorGainVga);
    }
    return;
  }
  if (strcmp(verb,"GAIN")==0) {
    char* rf=strtok(nullptr," \t");
    char* vga=strtok(nullptr," \t");
    unsigned long rfValue,vgaValue;
    if (rf && strcmp(rf,"AUTO")==0 && !vga) {
      gainRf=-1;
      Serial.println("OK GAIN AUTO");
    } else if (number(rf,rfValue) && number(vga,vgaValue) && rfValue<=6 && vgaValue<=7 &&
               !strtok(nullptr," \t")) {
      gainRf=rfValue;
      gainVga=vgaValue;
      Serial.printf("OK GAIN %d %d\n",gainRf,gainVga);
    } else {
      Serial.println("ERR GAIN");
    }
    return;
  }
  if (strcmp(verb,"RXPCM")!=0) {
    Serial.println("ERR COMMAND");
    return;
  }
  unsigned long khz;
  char* frequency=strtok(nullptr," \t");
  const char* side=strtok(nullptr," \t");
  const char* fine=strtok(nullptr," \t");
  const char* widthText=strtok(nullptr," \t");
  unsigned long width=2800;
  int32_t fineMilliHz=0;
  if (!number(frequency,khz) || khz<2400000 || khz>2483500 ||
      (fine && !referenceHz(fine,fineMilliHz,12000)) ||
      (widthText && (!number(widthText,width) || (width!=2400 && width!=2800 && width!=3600 && width!=12000))) ||
      strtok(nullptr," \t")) {
    Serial.println("ERR FREQUENCY");
    return;
  }
  if (!side || (strcmp(side,"USB")!=0 && strcmp(side,"LSB")!=0)) {
    Serial.println("ERR MODE");
    return;
  }
  if (ESP.getCpuFreqMHz()!=160) {
    Serial.println("ERR CPU160");
    return;
  }
  if (!phyReady) {
    Serial.println("ERR PHY");
    return;
  }
  const uint32_t lo=tuneCalibrated(khz,width==12000?fineMilliHz:0);
  if (!lo) {
    Serial.println("ERR TUNE");
    return;
  }
  setReceiveGain(gainRf,gainVga);
  Stats stats={};
  const uint32_t center=lo+lowIfHz;
  const int32_t offsetMilliHz=int32_t(int64_t(khz)*1000-center)*1000+fineMilliHz+rxRefMilliHz;
  rxAudio.reset(strcmp(side,"LSB")==0,offsetMilliHz,width);
  const uint32_t effectiveCenter=static_cast<int64_t>(center)-rxRefMilliHz/1000;
  Serial.printf("OK RX %lu %lu %s\n",static_cast<unsigned long>(effectiveCenter),
                static_cast<unsigned long>(SsbRxAudio::OutputRate),side);
  Serial.flush();
  const uint32_t ps=xt_rsil(15);
  runReceiver<false>(stats);
  xt_wsr_ps(ps);
  Serial.flush();
  delay(10);
  while (Serial.available()) Serial.read();
  setReceiveGain(-1,0);
  Serial.printf("\nEND samples=%lu sent=%lu iq=%lu skipped_iq=%lu timeouts=%lu invalid=%lu queue_drops=%lu max_late=%lu lo_hz=%lu peak_iq=%lu clipped_iq=%lu clipped_adc=%lu\n",
                static_cast<unsigned long>(stats.samples),static_cast<unsigned long>(stats.sent),
                static_cast<unsigned long>(stats.captured),static_cast<unsigned long>(stats.skipped),
                static_cast<unsigned long>(stats.timeouts),static_cast<unsigned long>(stats.invalid),
                static_cast<unsigned long>(stats.queueDrops),static_cast<unsigned long>(stats.maxLate),
                static_cast<unsigned long>(lo),static_cast<unsigned long>(stats.peakIq),
                static_cast<unsigned long>(stats.clippedIq),static_cast<unsigned long>(stats.clippedAdc));
}
}  // namespace

void setup() {
  Serial.begin(baud,SERIAL_8N1);
  Serial.setDebugOutput(false);
  phyReady=startPhy();
}

void loop() {
  static char line[48];
  static uint8_t length=0;
  static bool overflow=false;
  while (Serial.available()) {
    const char c=Serial.read();
    if (c=='\r') continue;
    if (c=='\n') {
      if (overflow) Serial.println("ERR COMMAND");
      else {
        line[length]='\0';
        command(line);
      }
      length=0;
      overflow=false;
    } else if (length<sizeof(line)-1) {
      line[length++]=c;
    } else {
      overflow=true;
    }
  }
}
