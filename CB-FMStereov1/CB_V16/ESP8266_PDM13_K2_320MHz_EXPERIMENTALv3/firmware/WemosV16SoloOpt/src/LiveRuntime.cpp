#include "build_config.h"

#include <stdint.h>
#include "platform/platform.h"

#ifndef LIVE_USE_SDK_RF
#define LIVE_USE_SDK_RF 0
#endif
#if LIVE_USE_SDK_RF
extern "C" void yield();
extern "C" uint8_t rom_i2c_readReg(uint8_t, uint8_t, uint8_t);
#define IRAM_ATTR __attribute__((section(".iram.text")))
#define LIVE_REALTIME_ENTRY IRAM_ATTR __attribute__((noinline))
#else
#define IRAM_ATTR
#define LIVE_REALTIME_ENTRY
#endif

#ifndef LIVE_ENABLE_RX
#define LIVE_ENABLE_RX 1
#endif
#ifndef LIVE_RX_MPX3
#define LIVE_RX_MPX3 1
#endif
#ifndef LIVE_TRIAL_PDM
#if LIVE_ENABLE_RX
#define LIVE_TRIAL_PDM 13
#else
#define LIVE_TRIAL_PDM 0
#endif
#endif
#ifndef LIVE_DEFAULT_PDM
#if LIVE_TRIAL_PDM
#define LIVE_DEFAULT_PDM LIVE_TRIAL_PDM
#else
#define LIVE_DEFAULT_PDM 10
#endif
#endif
#ifndef LIVE_MASH
#define LIVE_MASH 1
#endif
#ifndef LIVE_PCM_RX_FAST
#define LIVE_PCM_RX_FAST 1
#endif
#ifndef LIVE_RX_IQ_PROBE
#define LIVE_RX_IQ_PROBE 0
#endif
#ifndef LIVE_RX_IF_HZ
#define LIVE_RX_IF_HZ (LIVE_RX_WIDE_CAPTURE ? 12000u : 40739u)
#endif
#ifndef LIVE_ASM_EDGE
#define LIVE_ASM_EDGE 1
#endif
#ifndef LIVE_TX_UPPER_SIDE
#define LIVE_TX_UPPER_SIDE LIVE_USE_SDK_RF
#endif
#ifndef LIVE_TX_V2_NCO
#define LIVE_TX_V2_NCO (LIVE_USE_SDK_RF && LIVE_TX_UPPER_SIDE && LIVE_TRIAL_PDM == 13)
#endif
#ifndef LIVE_EDGE_CORRECT
#define LIVE_EDGE_CORRECT 1
#endif
#ifndef LIVE_EDGE_PROFILE
#define LIVE_EDGE_PROFILE 0
#endif
#ifndef LIVE_TRACE_PDM_DEADLINES
#define LIVE_TRACE_PDM_DEADLINES 0
#endif
#ifndef LIVE_PDM_BLOCK_ALIGNMENT
#define LIVE_PDM_BLOCK_ALIGNMENT 4
#endif
static_assert(!LIVE_TRIAL_PDM ||
              (LIVE_ENABLE_RX && (LIVE_TRIAL_PDM==6 || (LIVE_TRIAL_PDM>=8 && LIVE_TRIAL_PDM<=15)) &&
               LIVE_TRIAL_PDM!=10));
static_assert(LIVE_DEFAULT_PDM==10 ||
              (LIVE_TRIAL_PDM ? LIVE_DEFAULT_PDM==LIVE_TRIAL_PDM :
               LIVE_DEFAULT_PDM==16 || (!LIVE_ENABLE_RX && LIVE_DEFAULT_PDM==24)));

namespace {
using LivePlatform::Clock;
constexpr uint32_t cpuHz=320000000u, baud=1500000u, mpxHz=120000u;
constexpr uint32_t tone1=0x600005b8u, tone2=0x600005bcu;
constexpr uint32_t gate=0x40000u, kMask=1023u;
constexpr uint32_t pdmCenterK=4u;
constexpr uint16_t rfCenterK=LIVE_TX_V2_NCO ? 2u : pdmCenterK;
// K2 at a 160 MHz APB reproduces the V2's K4 offset at an 80 MHz APB.
constexpr int32_t rfLoOffsetHz=LIVE_TX_V2_NCO ? -312500+45000 :
    LIVE_TX_UPPER_SIDE ? -584000 : 666000;
constexpr uint32_t UART_FIFO=0x60000000u, UART_STATUS=0x6000001cu;
constexpr uint32_t UART_INT_RAW=0x60000004u, UART_INT_CLR=0x60000010u;
constexpr uint32_t UART_CONF0=0x60000020u;
constexpr uint32_t UART_RX_OVERFLOW_RAW=1u<<4, UART_RX_FRAME_RAW=1u<<3, UART_RX_PARITY_RAW=1u<<2;
constexpr int32_t MpxQ4FullScale=2047*16;

inline __attribute__((always_inline)) uint32_t rd32(uint32_t address) {
  return *reinterpret_cast<volatile uint32_t*>(address);
}
inline __attribute__((always_inline)) void wr32(uint32_t address,uint32_t value) {
  *reinterpret_cast<volatile uint32_t*>(address)=value;
}
inline __attribute__((always_inline)) void memw() { asm volatile("memw" ::: "memory"); }
inline __attribute__((always_inline)) uint32_t counter() {
  uint32_t cycle;
  asm volatile("rsr.ccount %0":"=a"(cycle));
  return cycle;
}
inline __attribute__((always_inline)) uint8_t fifoCount() { return rd32(UART_STATUS)&255u; }
inline __attribute__((always_inline)) bool uartSend(uint8_t value) {
  if ((rd32(UART_STATUS)>>16&255u)>=120u) return false;
  wr32(UART_FIFO,value);
  return true;
}
inline __attribute__((always_inline)) void uartFlushRx() {
  const uint32_t old=rd32(UART_CONF0);
  wr32(UART_CONF0,old|(1u<<17));memw();
  wr32(UART_CONF0,old&~(1u<<17));
  wr32(UART_INT_CLR,0x1ffu);memw();
}
inline __attribute__((always_inline)) void paired(uint32_t first,uint32_t second) {
  asm volatile("s32i %0,%2,0\n\ts32i %1,%2,4\n\tmemw" ::
               "a"(first),"a"(second),"a"(tone1):"memory");
}

inline __attribute__((always_inline)) uint32_t rfToneCode(uint32_t code) {
  if constexpr (LIVE_TX_V2_NCO) {
    // Translate the PDM grid as a whole. Saturate at zero when phase correction
    // asks for a lower code, since a negative code would wrap in the RF register.
    constexpr uint32_t offset=pdmCenterK-rfCenterK;
    return code>=offset ? code-offset : 0;
  }
  return code;
}

uint32_t head,tail,txPcmMissed,txPcmUnderruns,txPcmTailUnderruns,txPcmMinQueued;
#include "runtime/pcm_tx.h"
#if LIVE_ENABLE_RX
#include "runtime/iq_rx.h"
const Profile* rxProfile=&profiles[0];
Stats previousRx{};
Clock previousRxClock{};
#endif

Clock runningClock{};
uint32_t requestedCarrier=2442312500u;
int32_t receiveFine=0;
unsigned requestedPdm=LIVE_DEFAULT_PDM;
bool receiveSelected=false;

IRAM_ATTR void writeByte(uint8_t byte) {
  while (!uartSend(byte)) LivePlatform::feed();
}
IRAM_ATTR void text(const char* str) {
  while (*str) writeByte(uint8_t(*str++));
}
IRAM_ATTR void number(uint32_t n) {
  uint32_t power=1000000000u;
  bool started=false;
  for (unsigned digits=0;digits<10u;++digits) {
    uint8_t digit=0;
    while (n>=power) { n-=power;++digit; }
    if (started || digit || digits==9u) {
      writeByte(uint8_t('0'+digit));
      started=true;
    }
    if (digits<9u) power=pcmCreditPowers[digits+1u];
  }
}
LIVE_IRAM_SECTION("field") void field(const char* name,uint32_t value) { text(name);number(value); }

#if LIVE_TX_RF_BENCH
void dumpTxRf(bool boosted) {
  LivePlatform::TxRfSnapshot snapshot{};
  if (!LivePlatform::copyTxRfSnapshot(boosted,snapshot)) return;
  text(boosted ? "RFSTATE boosted" : "RFSTATE armed");
  field(" cpu=",snapshot.clock.cpuKHz);field(" apb=",snapshot.clock.busKHz);
  field(" analog=",snapshot.apwr);field(" cap1=",snapshot.txcap1);field(" cap2=",snapshot.txcap2);
  field(" p01=",snapshot.pbus01);field(" p41=",snapshot.pbus41);
  field(" p02=",snapshot.pbus02);field(" p12=",snapshot.pbus12);writeByte('\n');
  text("RFSTATE path");
  field(" p21=",snapshot.pbus21);field(" p71=",snapshot.pbus71);
  field(" p11=",snapshot.pbus11);field(" p61=",snapshot.pbus61);
  field(" iq15=",snapshot.txiq15);field(" iq16=",snapshot.txiq16);field(" iq17=",snapshot.txiq17);
  field(" iqreg=",snapshot.txiqMmio);writeByte('\n');
  text("RFSTATE tone");
  field(" t1=",snapshot.tone1);field(" t2=",snapshot.tone2);
  field(" pbus=",snapshot.pbusCommand);field(" rx=",snapshot.rxControl);
  field(" locked=",snapshot.locked);writeByte('\n');
}
#endif

struct Session {
  uint32_t due,phase,baseA,baseB,lastWord,step,fraction;
  uint32_t ms,untilMs,lastBytes,lastInputMs,frames,edges,late,missed,peakLate,concealed;
  uint32_t blockLate,blockMissed,mode,modeChanges,firstMissSlot,firstMissMs;
  uint32_t accumulator1,accumulator2,previousCarry;
  int32_t debt,mpx,edgeCorrection;
  StereoPredistortion stereoPredistortion;
  bool source;
};
Session previousTx{};
Clock previousTxClock{};
#if LIVE_EDGE_PROFILE
uint32_t lateSlots[24];
#endif
#if LIVE_TRACE_PDM_DEADLINES
struct PdmDeadlineTrace {
  uint32_t slot, mode, ms, late, period, stoppedAt, missedInBlock;
  uint32_t beforeEpc3, missedEpc3;
};
PdmDeadlineTrace deadlineTrace;
inline __attribute__((always_inline)) uint32_t readEpc3() {
  uint32_t value;
  asm volatile("rsr %0,epc3" : "=a"(value));
  return value;
}
void reportDeadlineTrace() {
  text("OK DEADLINE");
  field(" slot=",deadlineTrace.slot);field(" mode=",deadlineTrace.mode);field(" ms=",deadlineTrace.ms);
  field(" late=",deadlineTrace.late);field(" period=",deadlineTrace.period);
  field(" switch_ms=",deadlineTrace.stoppedAt);field(" block_missed=",deadlineTrace.missedInBlock);
  field(" epc3_before=",deadlineTrace.beforeEpc3);field(" epc3_miss=",deadlineTrace.missedEpc3);
  writeByte('\n');
}
#endif

#if LIVE_ASM_EDGE
inline __attribute__((always_inline)) uint32_t waitEdge(uint32_t deadline,uint32_t period,
                                                       uint32_t first,uint32_t second,bool changed) {
  uint32_t late;
  // Both words are ready before polling. On an expired cell, keep both tones as they are.
  asm volatile(
      "1: rsr.ccount %[late]\n\t"
      "sub %[late],%[late],%[deadline]\n\t"
      "bltz %[late],1b\n\t"
      "bgeu %[late],%[period],2f\n\t"
      "beqz %[changed],2f\n\t"
      "s32i %[first],%[tone],0\n\t"
      "s32i %[second],%[tone],4\n\t"
      "memw\n"
      "2:"
      : [late] "=&a"(late)
      : [deadline] "a"(deadline), [period] "a"(period), [tone] "a"(tone1),
        [first] "a"(first), [second] "a"(second), [changed] "a"(changed)
      : "memory");
  return late;
}
#endif

// Keep the PCM parser out of the shortest unrolled cells to limit register pressure.
IRAM_ATTR __attribute__((noinline,optimize("O2"))) void uartSplitStep() {
  (void)pcmUartRuntimeStep<true>();
}

template<unsigned Cells,unsigned Slot>
__attribute__((always_inline)) inline void cell(Session& s) {
  constexpr uint32_t cellHz=mpxHz*Cells;
  constexpr uint32_t periodQ16=uint32_t((uint64_t(cpuHz)*65536u+cellHz/2u)/cellHz);
  const uint32_t phase=s.phase+periodQ16;
  const uint32_t period=phase>>16;
  s.phase=phase&65535u;
#if LIVE_MASH
  const int32_t first=int32_t(s.accumulator1+s.fraction)+
      (LIVE_EDGE_CORRECT?s.edgeCorrection:0);
  s.accumulator1=first&65535u;
  const uint32_t second=s.accumulator2+s.accumulator1;
  s.accumulator2=second&65535u;
  const uint32_t carry=second>>16;
  const uint32_t shapedCode=s.step+(first>>16)+carry-s.previousCarry;
  // Limit the tuning word independently of the delay correction.
  const uint32_t code=rfToneCode(LIVE_EDGE_CORRECT ? shapedCode&7u : shapedCode);
  s.previousCarry=carry;
#else
  const int32_t weight=int32_t(period<<16);
  const int32_t area=s.debt+int32_t(s.fraction*period);
  const bool high=area>=weight/2;
  const uint32_t code=rfToneCode(s.step+uint32_t(high));
#endif
  const uint32_t deadline=s.due;
  const bool changed=code!=s.lastWord;
  uint32_t late;
#if LIVE_ASM_EDGE
  late=waitEdge(deadline,period,s.baseA|code,s.baseB|code,changed);
#else
  do { late=counter()-deadline; } while (int32_t(late)<0);
#endif
  if (LIVE_MASH && LIVE_EDGE_CORRECT) {
    // A late write extends the previous code. Return that phase area in the next cell.
    constexpr int32_t correctionQ16=int32_t((uint64_t(cellHz)*65536u+cpuHz/2u)/cpuHz);
    s.edgeCorrection=(changed && late<period && s.lastWord!=UINT32_MAX) ?
        (int32_t(code)-int32_t(s.lastWord))*int32_t(late)*correctionQ16 : 0;
  }
  if (late<period) {
#if !LIVE_MASH
    s.debt=high ? area-weight : area;
#endif
    if (changed) {
#if !LIVE_ASM_EDGE
      paired(s.baseA|code,s.baseB|code);
#endif
      s.lastWord=code;
      ++s.edges;
      if (late>s.peakLate) s.peakLate=late;
      if (late*3u>period) {
        ++s.late;++s.blockLate;
#if LIVE_EDGE_PROFILE
        ++lateSlots[Slot];
#endif
      }
    }
  } else {
#if !LIVE_MASH
    const int32_t decision=s.lastWord>rfToneCode(s.step) ? weight : 0;
    const int32_t residual=area-decision;
    s.debt=residual>weight ? weight : residual< -weight ? -weight : residual;
#endif
#if LIVE_TRACE_PDM_DEADLINES
    if (s.missed==0) {
      deadlineTrace.slot=Slot;
      deadlineTrace.mode=Cells;
      deadlineTrace.ms=s.ms;
      deadlineTrace.late=late;
      deadlineTrace.period=period;
      deadlineTrace.missedEpc3=readEpc3();
    }
#endif
    if (!s.missed) {
      s.firstMissSlot=Slot+1u;
      s.firstMissMs=s.ms;
    }
    ++s.missed;
    ++s.blockMissed;
  }
  s.due=deadline+period;

  constexpr bool splitFir=Cells>=12 && Cells<=16;
  constexpr bool uartSlot=Slot==1 || Slot==5 || (Cells>=12 && Slot==11) ||
                          (Cells==14 && Slot==12) || (Cells>=15 && Slot==14);
  if constexpr (Slot==0) s.source=c6StageSample();
  if constexpr (uartSlot) {
    // Split the UART level read from the data read in the shorter PCM slots.
    if (!pcmStopRequested) {
      if constexpr (splitFir) uartSplitStep();
      else (void)pcmUartRuntimeStep();
    }
  }
  if constexpr (Slot==2) {
    if (!s.source && c6Dsp.phase>=10u) {
      c6StagedPair.left/=2;
      c6StagedPair.right/=2;
    }
    c6StartStagedFir(Cells==13);
  }
  if constexpr (Slot==3) {
    if (s.source) c6EnvelopeStep();
    else c6RdsInterpolated=c6RdsStep=c6RdsCurrent=0;
  }
  if constexpr (Cells<=11) {
    if constexpr (Slot==4) s.mpx=pdmRenderMpx();
    if constexpr (Slot==(Cells==6 ? 2 : 6)) (void)pcmCreditStep(s.ms);
  } else if constexpr (Cells==13) {
    if constexpr (Slot==4) c6SoloFirPart(0);
    if constexpr (Slot==6) c6SoloFirPart(5);
    if constexpr (Slot==7) c6SoloFirPart(10);
    if constexpr (Slot==8) c6StagePredistortion(s.stereoPredistortion,c6FirLeft>>10,c6FirRight>>10);
    if constexpr (Slot==10) (void)pcmCreditStep(s.ms);
  } else if constexpr (splitFir) {
    if constexpr (Slot==4) c6FirPart<0,3>();
    if constexpr (Slot==6) c6FirPart<3,3>();
    if constexpr (Slot==8) s.mpx=c6MixMpx(c6FirLeft>>10,c6FirRight>>10);
    if constexpr (Slot==10) (void)pcmCreditStep(s.ms);
  } else {
    if constexpr (Slot==4) c6FirPart<0,2>();
    if constexpr (Slot==6) c6FirPart<2,2>();
    if constexpr (Slot==8) c6FirPart<4,2>();
    if constexpr (Slot==9) s.mpx=c6MixMpx(c6FirLeft>>10,c6FirRight>>10);
    if constexpr (Slot==12 || Slot==16) (void)pcmCreditStep(s.ms);
  }
  // The shorter grids run maintenance before publishing their audio sample.
  if constexpr (Slot==(Cells<=8 || Cells==13 ? 3 : 7)) {
    if (--s.untilMs==0u) {
      s.untilMs=120;
      ++s.ms;
      if (s.lastBytes!=pcmTxRuntimeBytes) {
        s.lastBytes=pcmTxRuntimeBytes;
        s.lastInputMs=s.ms;
      }
      LivePlatform::feed();
      (void)pcmUartErrorStep();
    }
  }
  if constexpr ((Cells<=11 && Slot==(Cells==6 ? 4 : Cells==8 ? 7 : 8)) ||
                (splitFir && Slot==9) || (Cells==24 && Slot==10)) {
    if (s.source) {
      c6PublishSample();
      ++tail;
      txPcmTailUnderruns=0;
    } else {
      ++s.concealed;
      ++txPcmTailUnderruns;
    }
  }
  if constexpr (Slot==Cells-1) {
    if constexpr (Cells==13) s.mpx=c6PredistortMpx(s.stereoPredistortion);
    // Select the FM polarity of the stronger side of the LO.
    constexpr int32_t direction=LIVE_TX_UPPER_SIDE ? 24576 : -24576;
    const int32_t demand=(s.mpx*direction+16384)>>15;
    s.step=uint32_t(int32_t(pdmCenterK)+(demand>>16));
    s.fraction=uint32_t(demand)&65535u;
  }
}

template<unsigned Cells,unsigned Slot=0>
__attribute__((always_inline)) inline void sample(Session& s) {
  cell<Cells,Slot>(s);
  if constexpr (Slot+1u<Cells) sample<Cells,Slot+1u>(s);
}

template<unsigned Cells>
__attribute__((always_inline)) inline void runPdmBlock(Session& s) {
  // The silicon is qualified by the crystal before entering these deadlines.
  for (unsigned once=0;once<1200u;++once) sample<Cells>(s);
  s.frames+=1200u;
}

template<unsigned Cells>
IRAM_ATTR __attribute__((noinline,optimize("O2"),aligned(LIVE_PDM_BLOCK_ALIGNMENT))) void runBlock(Session& s) {
  runPdmBlock<Cells>(s);
}

// GCC may discard a section attribute on an implicitly instantiated template.
template<>
LIVE_IRAM_SECTION("pdm13") __attribute__((noinline,optimize("O2"),aligned(LIVE_PDM_BLOCK_ALIGNMENT)))
void runBlock<13>(Session& s) {
  runPdmBlock<13>(s);
}

template<>
LIVE_IRAM_SECTION("pdm10") __attribute__((noinline,optimize("O2"),aligned(LIVE_PDM_BLOCK_ALIGNMENT)))
void runBlock<10>(Session& s) {
  runPdmBlock<10>(s);
}

IRAM_ATTR bool prefill(uint32_t& quietAgeMs) {
  constexpr unsigned readyMarkerBytes=4;
  // V16 checks for at least 400 consecutive zeroes before READY. Leave room
  // for bytes lost during the serial transition and repeat the whole fence.
  constexpr unsigned readySequenceBytes=512+readyMarkerBytes;
  const uint32_t start=counter();
  uint32_t millis=0, next=start+320000u, lastReady=0;
  uint32_t lastBytes=0, lastInput=0;
  const uint32_t startLevel=(pcmTxFlow ? PcmTxFlowPrefillFrames : PcmTxLegacyPrefillFrames)
      * PcmTxMpxPerFrame;
  unsigned readyRemaining=readySequenceBytes;
  while (head-tail<startLevel) {
    if (int32_t(counter()-next)>=0) {
      ++millis;
      next+=320000u;
      if (!readyRemaining && millis-lastReady>=25u && !pcmTxRuntimeBytes &&
          pcmCreditStage==PcmCreditStage::Idle) {
        readyRemaining=readySequenceBytes;
      }
      if (lastBytes!=pcmTxRuntimeBytes) {
        lastBytes=pcmTxRuntimeBytes;
        lastInput=millis;
      }
      LivePlatform::feed();
    }
    if (pcmTxProtocolError) return false;
    // Play short PTT bursts even when they end before the full reserve builds.
    if (head!=tail && (pcmStopRequested || millis-lastInput>=PcmTxShortPrefillQuietMs)) break;
    if (millis>=1800u || pcmStopRequested) return false;
    (void)pcmUartErrorStep();
    (void)pcmUartRuntimeStep();
    if (readyRemaining) {
      if (uartSend(readyRemaining>readyMarkerBytes ? 0 : 0xef) && --readyRemaining==0) {
        lastReady=millis;
        pcmTxFlowReady=pcmTxFlow;
      }
    } else {
      // V16's hybrid sender times out on a spent grant unless the limit advances.
      (void)pcmCreditStep<true>(millis);
    }
  }
  quietAgeMs=lastBytes==pcmTxRuntimeBytes ? millis-lastInput : 0;
  pcmTxGrantAt=0;
  pcmTxLastCreditPoll=UINT32_MAX;
  return true;
}

__attribute__((noinline)) void sessionDiagnostics(const Session& s) {
  text("OK LIVE320");
  field(" cpu_khz=",previousTxClock.cpuKHz);field(" bus_khz=",previousTxClock.busKHz);
  field(" pdm=",s.mode);field(" switches=",s.modeChanges);field(" ms=",s.ms);
  field(" mash=",LIVE_MASH);
  field(" edges=",s.edges);field(" late=",s.late);field(" missed=",s.missed);
  field(" peak_late=",s.peakLate);field(" concealed=",s.concealed);
  field(" first_miss_cell=",s.firstMissSlot);field(" first_miss_ms=",s.firstMissMs);
  field(" grants=",pcmCreditLines);field(" max_gap_ms=",pcmCreditMaxGapMs);
  field(" bad_marker_bytes=",pcmTxDesyncBytes);field(" lost_input_frames=",pcmTxLostFrames);
  field(" last_grant=",pcmTxGranted);text("\n");
#if LIVE_EDGE_PROFILE
  text("OK LATE_SLOTS");
  for (uint32_t count:lateSlots) { text(" ");number(count); }
  text("\n");
#endif
}

void finish(const Session& s,const char* fault) {
  if (fault) { text("ERR ");text(fault);text("\n"); }
  text("OK PCM TX");
  field(" frames=",pcmTxFrameRead);field(" input=",pcmTxFrameWrite);field(" peak=",pcmTxPeakFrames);
  field(" missed=",s.missed);field(" underrun=",s.concealed-txPcmTailUnderruns);
  field(" fifo=",pcmTxFifoErrors);field(" protocol=",pcmTxProtocolError?1u:0u);text("\n");
  sessionDiagnostics(s);
  if (pcmStopRequested) text("OK STOP\n");
}

LIVE_REALTIME_ENTRY void transmit(uint8_t gain,bool flow) {
  if (!receiveSelected) { text("ERR SELECT_RX\n");return; }
#if LIVE_TRACE_PDM_DEADLINES
  deadlineTrace={};
#endif
#if LIVE_EDGE_PROFILE
  for (auto& count:lateSlots) count=0;
#endif
  head=tail=0;
  resetPcmTx(flow);
  LivePlatform::drainUart();
  if (!LivePlatform::armTx(uint32_t(int32_t(requestedCarrier)+rfLoOffsetHz),gain,0,rfCenterK)) {
    text("ERR TX_RF\n");return;
  }
  if (!LivePlatform::boost320(runningClock)) {
    LivePlatform::stopTx(runningClock);
    LivePlatform::setUartBaud(baud,runningClock);
    text("ERR CLOCK320");
#if LIVE_USE_SDK_RF
    const Clock measured=LivePlatform::lastBoostMeasurement();
    field(" cpu_khz=",measured.cpuKHz);field(" bus_khz=",measured.busKHz);
#endif
    writeByte('\n');
    return;
  }
  LivePlatform::setUartBaud(baud,runningClock);
  uartFlushRx();
  previousTxClock=runningClock;
  Session s{};
  s.mode=requestedPdm;
  s.untilMs=120;
  const char* fault=nullptr;
  uint32_t quietAgeMs=0;
  if (prefill(quietAgeMs)) {
    s.lastBytes=pcmTxRuntimeBytes;
    s.lastInputMs=0u-quietAgeMs;
    s.baseA=(rd32(tone1)&~kMask)|gate;
    s.baseB=(rd32(tone2)&~kMask)|gate;
    s.step=pdmCenterK;
    s.lastWord=UINT32_MAX;
#if LIVE_TRACE_PDM_DEADLINES
    deadlineTrace.beforeEpc3=readEpc3();
#endif
    s.due=counter()+4096u;
    for (;;) {
      s.blockLate=s.blockMissed=0;
      #if !LIVE_ENABLE_RX
      if (s.mode==24u) runBlock<24>(s);
      else
      #endif
      #if LIVE_TRIAL_PDM
      if (s.mode==LIVE_TRIAL_PDM) runBlock<LIVE_TRIAL_PDM>(s);
      #else
      if (s.mode==16u) runBlock<16>(s);
      #endif
      else runBlock<10>(s);
      if (s.blockMissed>1u && s.mode>10u) {
#if LIVE_TRACE_PDM_DEADLINES
        deadlineTrace.stoppedAt=s.ms;
        deadlineTrace.missedInBlock=s.blockMissed;
#endif
        s.mode=s.mode==24u?16u:10u;
        ++s.modeChanges;
      }
      // A host pause can outlast the UART quiet threshold while audio remains queued.
      if (pcmTxProtocolError || (head==tail &&
          (pcmStopRequested || s.ms-s.lastInputMs>=PcmTxEndQuietMs))) break;
    }
    if (pcmTxProtocolError) fault=pcmTxProtocolError;
  } else if (!pcmStopRequested) {
    fault=pcmTxProtocolError?pcmTxProtocolError:"TX_ARM_TIMEOUT";
  }
  paired(rd32(tone1)&~gate,rd32(tone2)&~gate);
  LivePlatform::drainUart();
  LivePlatform::stopTx(runningClock);
  LivePlatform::setUartBaud(baud,runningClock);
  uartFlushRx();
  previousTx=s;
  finish(s,fault);
  receiveSelected=!pcmStopRequested;
}

#if LIVE_ENABLE_RX
#if LIVE_RX_IQ_PROBE
#include "runtime/iq_probe.h"
#endif
LIVE_REALTIME_ENTRY void listen() {
  const uint32_t rfHz=uint32_t(int64_t(requestedCarrier)+receiveFine);
  if (!LivePlatform::armRx(uint32_t(int64_t(rfHz)+LIVE_RX_IF_HZ))) {
    receiveSelected=false;
    text("ERR RX_RF\n");
    return;
  }
  if (LIVE_PCM_RX_FAST && !LivePlatform::boostRx320(runningClock)) {
    const bool restored=LivePlatform::stopRx(runningClock);
    // A command can arrive while RX is entering the fast clock. The platform
    // leaves it in the FIFO, so let the command loop handle it at 160 MHz.
    if (restored && (rd32(UART_STATUS)&255u)) return;
    receiveSelected=false;
    text("ERR RX_CLOCK\n");
    return;
  }
  previousRxClock=runningClock;
  text("OK RX ");number(rfHz);writeByte(' ');
  #if LIVE_RX_MPX3
  number(rxProfile->audioRate);
  #else
  number(pcmRxRate);
  #endif
  writeByte(' ');
  text(rxProfile->name);writeByte('\n');
  previousRx={};
  const uint32_t rateClock=runningClock.cpuKHz*1000u;
  runReceiver(*rxProfile,previousRx,rateClock);
  if (!LivePlatform::stopRx(runningClock)) {
    receiveSelected=false;
    text("ERR RX_CLOCK\n");
  }
}
#endif

__attribute__((noinline)) bool starts(const char*& text,const char* prefix) {
  const char* end=text;
  while (*prefix) if (*end++!=*prefix++) return false;
  text=end;
  return true;
}
__attribute__((noinline)) uint32_t decimal(const char*& c) {
  uint32_t value=0;
  while (*c>='0'&&*c<='9') {
    const uint32_t digit=uint32_t(*c++-'0');
    if (value>429496729u||(value==429496729u&&digit>5u)) return UINT32_MAX;
    value=value*10u+digit;
  }
  return value;
}
void command(const char* c) {
  if (starts(c,"STATUS")&&!*c) { text("OK STATUS CB_FM_STEREO 4\n");return; }
  if (starts(c,"CAPABILITIES?")&&!*c) { text("OK CAPABILITIES RX=2.4 TX=2.4\n");return; }
#if LIVE_TRACE_PDM_DEADLINES
  if (starts(c,"DEADLINE")&&!*c) { reportDeadlineTrace();return; }
#endif
#if LIVE_TX_RF_BENCH
  if (starts(c,"TXDUMP")&&!*c) {
    dumpTxRf(false);
    dumpTxRf(true);
    text("OK TXDUMP\n");
    return;
  }
#endif
  if (starts(c,"CAPS")&&!*c) {
    text("OK CAPS PCM12\nOK PCM FLOW\n");
    #if LIVE_ENABLE_RX && LIVE_RX_MPX3
    text("OK RX MPX3\n");
    #elif LIVE_ENABLE_RX
    text("OK RXBLEND 1\n");
    #endif
    return;
  }
  if (starts(c,"DIAG")&&!*c) {
    sessionDiagnostics(previousTx);
    #if LIVE_ENABLE_RX
    text("OK DIAG RX");
    field(" samples=",previousRx.samples);field(" captured=",previousRx.captured);
    field(" skipped=",previousRx.skipped);field(" timeouts=",previousRx.timeouts);
    field(" invalid=",previousRx.invalid);field(" sent=",previousRx.sent);
    field(" dropped=",previousRx.queueDrops);field(" late=",previousRx.maxLate);writeByte('\n');
    #if LIVE_RX_MPX3
    text("OK RXMPX DIAG");
    field(" cpu_khz=",previousRxClock.cpuKHz);field(" bus_khz=",previousRxClock.busKHz);
    field(" frames=",previousRx.sent/128u);
    #else
    text("OK RXPCM DIAG");
    field(" cpu_khz=",previousRxClock.cpuKHz);field(" bus_khz=",previousRxClock.busKHz);
    field(" pairs=",previousRx.pcmPairs);field(" frames=",previousRx.pcmFrames);
    field(" locked_frames=",previousRx.pcmLockedFrames);field(" dsp_peak=",previousRx.pcmDspPeak);
    #endif
    writeByte('\n');
    #endif
    return;
  }
  if (starts(c,"STOP")&&!*c) { receiveSelected=false;text("OK STOP\n");return; }
  #if LIVE_ENABLE_RX && LIVE_RX_IQ_PROBE
  if (starts(c,"RXIQ ")) {
    const uint32_t hz=decimal(c);
    if (*c++!=' ') { text("ERR RXIQ_ARGUMENT\n");return; }
    const uint32_t rate=decimal(c);
    if (*c++!=' ') { text("ERR RXIQ_ARGUMENT\n");return; }
    const uint32_t aperture=decimal(c);
    uint32_t action=0;
    if (*c==' ') { ++c; action=decimal(c); }
    if (*c || hz<2401000000u || hz>2482500000u || rate<30000u || rate>500000u ||
        aperture<16u || aperture>1024u || action>16u) { text("ERR RXIQ_ARGUMENT\n");return; }
    captureIqBlock(hz,rate,aperture,action);
    return;
  }
  #endif
  #if LIVE_ENABLE_RX && LIVE_RX_MPX3
  if (starts(c,"RX ")) {
  #else
  if (starts(c,"RXPCM ")) {
  #endif
    const uint32_t hz=decimal(c);
    if (hz<2401000000u||hz>2482500000u||*c++!=' ') { text("ERR FREQUENCY\n");return; }
    #if LIVE_ENABLE_RX
    const Profile* matched=nullptr;
    for (const auto& profile:profiles) {
      const char* end=c;
      if (starts(end,profile.name) && (!*end || *end==' ')) { matched=&profile;c=end;break; }
    }
    if (!matched) { text("ERR MODE\n");return; }
    rxProfile=matched;
    #if !LIVE_RX_MPX3
    pcmReceiver.setBlend(-1);
    #endif
    #else
    if (!starts(c,"HQ")) { text("ERR MODE\n");return; }
    #endif
    requestedCarrier=hz;
    receiveFine=0;
    if (*c==' ') {
      ++c;
      const bool neg=*c=='-';
      if (neg || *c=='+') ++c;
      const uint32_t fine=decimal(c);
      if (fine<=50000u) receiveFine=neg?-int32_t(fine):int32_t(fine);
    }
    receiveSelected=true;
    #if !LIVE_ENABLE_RX
    text("OK RX ");number(requestedCarrier+receiveFine);text(" 40000 HQ\n");
    #endif
    return;
  }
  if (starts(c,"PDM ")) {
    const uint32_t mode=decimal(c);
    const bool supported=mode==10u || (LIVE_TRIAL_PDM ? mode==LIVE_TRIAL_PDM :
                                      mode==16u || (!LIVE_ENABLE_RX && mode==24u));
    if (*c||!supported) { text("ERR PDM\n");return; }
    requestedPdm=mode;text("OK PDM ");number(mode);text("\n");return;
  }
  const bool flow=starts(c,"TXFLOW ");
  if (flow||starts(c,"TXPCM ")) {
    const char* valueStart=c;
    const uint32_t power=decimal(c);
    if (*c||c==valueStart||power>191u) { text("ERR TX_APWR\n");return; }
    transmit(uint8_t(power),flow);
    return;
  }
  text("ERR COMMAND\n");
}
} // namespace

extern "C" [[noreturn]] void runLiveRadio() {
  if (!LivePlatform::boot160(runningClock)) {
#if LIVE_USE_SDK_RF
    text("ERR SDK_CLOCK");
    field(" cpu_khz=",runningClock.cpuKHz);field(" bus_khz=",runningClock.busKHz);
    field(" dport=",rd32(0x3ff00014u));field(" frc2=",rd32(0x60000628u));
    field(" pll1=",rom_i2c_readReg(103,4,1));field(" pll2=",rom_i2c_readReg(103,4,2));
    writeByte('\n');
#endif
    for (;;) LivePlatform::feed();
  }
  LivePlatform::setUartBaud(baud,runningClock);
  #if LIVE_ENABLE_RX
  prepareTables();
  #endif
  char line[48]{};
  unsigned length=0;
  bool invalid=false;
  for (;;) {
    LivePlatform::feed();
    uint8_t byte;
    #if LIVE_ENABLE_RX
    if (!pcmRxCommands.pop(byte) && !LivePlatform::readUart(byte)) {
    #else
    if (!LivePlatform::readUart(byte)) {
    #endif
      #if LIVE_ENABLE_RX
      if (receiveSelected && !length && !invalid) {
        listen();
        continue;
      }
      #endif
      #if LIVE_USE_SDK_RF
      yield();
      #endif
      continue;
    }
    if (byte=='\r') continue;
    if (byte=='\n') {
      line[length]='\0';
      if (length && !invalid) command(line);
      length=0;
      invalid=false;
    } else if (byte>=32u&&byte<=126u&&length+1u<sizeof(line)) {
      line[length++]=char(byte);
    } else {
      invalid=true;
    }
  }
}
