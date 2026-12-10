#pragma once

#ifndef LIVE_ASM_PCM
#define LIVE_ASM_PCM 0
#endif
#ifndef LIVE_TX_RDS_GAIN_Q1
#define LIVE_TX_RDS_GAIN_Q1 8
#endif

// C6 MPX synthesis with an experimental six-tap audio interpolator.
// The original PCM12 credit protocol is preserved.
// The PCM producer runs in fixed cell slots.
// head: complete ingress frames in MPX units; tail: actual played samples.


constexpr uint32_t PcmTxSamplesPerFrame = 108;
constexpr uint32_t PcmTxAudioSize = 3 * PcmTxSamplesPerFrame;
constexpr uint32_t PcmTxRdsSize = 30;
constexpr uint32_t PcmTxBodySize = 4 + PcmTxAudioSize + PcmTxRdsSize;
// Leave DRAM for the SDK's Wi-Fi allocations in the Arduino build.
constexpr uint32_t PcmTxQueueFrames = LIVE_USE_SDK_RF ? 64 : 128;
constexpr uint32_t PcmTxMpxPerFrame = PcmTxSamplesPerFrame * 10 / 3;
constexpr uint32_t PcmTxFlowWindow = LIVE_USE_SDK_RF ? 60 : 96;
constexpr uint32_t PcmTxFlowStep = 4;
constexpr uint32_t PcmTxFlowRefreshMs = 25;
constexpr uint32_t PcmTxFlowPrefillFrames = LIVE_USE_SDK_RF ? 56 : 88;
constexpr uint32_t PcmTxPrefillCreditLead = 32;
constexpr uint32_t PcmTxLegacyPrefillFrames = 24;
constexpr uint32_t PcmTxShortPrefillQuietMs = 60;
constexpr uint32_t PcmTxEndQuietMs = 150;
constexpr uint32_t PcmTxProducerCycles = cpuHz / 8000;
static_assert(MpxQ4FullScale <= INT16_MAX, "Le multiplex Q4 doit tenir dans le tampon TX");
static_assert(PcmTxFlowWindow < PcmTxQueueFrames, "Fenêtre PCM trop grande pour la file d’entrée");
static_assert(PcmTxFlowPrefillFrames <= PcmTxFlowWindow, "Fenêtre PCM trop petite");

static_assert((PcmTxQueueFrames & (PcmTxQueueFrames - 1)) == 0,
              "The PCM ingress queue uses a power-of-two mask");

#define PCM_PDM_INLINE static inline __attribute__((always_inline))

static uint8_t pcmTxFrames[PcmTxQueueFrames][PcmTxBodySize];
static uint32_t pcmTxFrameWrite, pcmTxFrameRead;
static uint32_t pcmTxLostFrames,pcmTxDesyncBytes;
static uint32_t pcmTxExpectedIndex, pcmTxReceivedIndex, pcmTxPeakFrames;
#if LIVE_ASM_PCM && defined(__XTENSA__)
struct alignas(4) PcmRxProgress {
  uint16_t bodyOffset;
  uint8_t cachedCount;
  uint8_t magicOffset;
  uint32_t runtimeBytes;
};
static_assert(sizeof(PcmRxProgress)==8 && __BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__);
static_assert(__builtin_offsetof(PcmRxProgress,cachedCount)==2);
static_assert(__builtin_offsetof(PcmRxProgress,magicOffset)==3);
static_assert(__builtin_offsetof(PcmRxProgress,runtimeBytes)==4);
static PcmRxProgress pcmRxProgress;
static uint16_t& pcmTxBodyOffset=pcmRxProgress.bodyOffset;
static uint8_t& pcmRxCachedCount=pcmRxProgress.cachedCount;
static uint8_t& pcmTxMagicOffset=pcmRxProgress.magicOffset;
static uint32_t& pcmTxRuntimeBytes=pcmRxProgress.runtimeBytes;
#else
static uint16_t pcmTxBodyOffset;
static uint8_t pcmTxMagicOffset;
#endif
static uint8_t pcmStopOffset;
static bool pcmStopRequested;
static bool pcmTxSequenceStarted;
static const char* pcmTxProtocolError;
static uint32_t pcmTxFifoErrors, pcmTxLastUartError, pcmTxWorstPairCycles;
static uint16_t pcmTxPairOffset;
static bool pcmTxFlow, pcmTxFlowReady;
static uint32_t pcmTxGranted, pcmTxGrantAt, pcmTxLastCreditPoll;
static uint32_t pcmTxPlayed, pcmTxPlayedSamples;
static uint32_t pcmCreditLines, pcmCreditMaxGapMs;
constexpr uint32_t PcmCreditLowWater = 4u;
// A grant only increases when both real queue space and playback window allow it.
template<bool Prefill=false>
PCM_PDM_INLINE uint32_t pcmCreditCandidate() {
  const uint32_t room = pcmTxFrameRead - pcmTxPlayed + PcmTxQueueFrames;
  uint32_t window = room < PcmTxFlowWindow ? room : PcmTxFlowWindow;
  if constexpr (Prefill) {
    const uint32_t prefillLimit = pcmTxFrameWrite + PcmTxPrefillCreditLead;
    if (prefillLimit < window) window = prefillLimit;
  }
  return pcmTxPlayed + pcmTxLostFrames + window;
}

// SPDX-License-Identifier: GPL-3.0-or-later (C6 DSP adaptation)
#include "c6_pdm10_tables_port.h"
struct alignas(4) C6Stereo {int16_t left,right;};
constexpr unsigned C6HistoryLength = 32;
struct C6State {C6Stereo history[2*C6HistoryLength];uint32_t at,phase;};
struct C6Work {const C6Stereo* samples;const int16_t* coeff;uint8_t phase;bool filter;};
struct alignas(8) PdmMpxRow {int16_t difference,rds,pilot,stereoQuadrature;};
struct PdmMpxTable {
  PdmMpxRow rows[120];
  constexpr PdmMpxTable():rows{}{
    for(unsigned phase=0;phase<120u;++phase){
      // Match the recovered L-R gain to L+R on the K2 RF path.
      // Fold this calibration into the table and leave the pilot and RDS alone.
      const int32_t difference=c6_pdm10_tables::Difference[phase];
      const int32_t scaled=difference*259+(difference<0 ? -125 : 125);
      // The RF fit gives k=0.190 for the centered derivative. Store k/2
      // times negative cosine for the unscaled two-sample difference.
      const int32_t quadrature=c6_pdm10_tables::Difference[(phase+15u)%120u];
      const int32_t odd=quadrature*4921+(quadrature<0 ? -25000 : 25000);
      rows[phase]={int16_t(scaled/250),c6_pdm10_tables::RdsCarrier[phase],
                   c6_pdm10_tables::Pilot[phase],int16_t(odd/50000)};
    }
  }
};
static PdmMpxTable PdmMpx;

struct DampedStereoCoefficients {
  int16_t difference, quadrature;
};
struct DampedStereoTable {
  DampedStereoCoefficients rows[120];
  constexpr DampedStereoTable(int32_t differenceSine,int32_t differenceQuadrature,
                             int32_t derivativeSine,int32_t derivativeQuadrature):rows{}{
    for(unsigned phase=0;phase<120u;++phase){
      // Rotate and scale the existing K2 stereo correction for the damped
      // K3 path. The fit uses both decoded channels from 100 Hz to 14 kHz.
      const int32_t sine=c6_pdm10_tables::Difference[phase];
      const int32_t cosine=c6_pdm10_tables::Difference[(phase+15u)%120u];
      const int32_t inPhase=differenceSine*sine+differenceQuadrature*cosine;
      const int32_t derivative=derivativeSine*sine+derivativeQuadrature*cosine;
      rows[phase]={int16_t((inPhase+(inPhase<0 ? -16384 : 16384))/32768),
                   int16_t((derivative+(derivative<0 ? -16384 : 16384))/32768)};
    }
  }
};
static DampedStereoTable DampedStereo{34392,-583,55,3267};
// Fit the gain and phase on the PDM17 45.4 kHz profile's 100 Hz–14 kHz sweep.
static DampedStereoTable Stereo45Mpx{33893,-438,41,3220};
static DampedStereoTable Stereo18Mpx{33817,-437,41,3213};
// Fractional-delay fit over 0..15 kHz at 36 kHz, with Q14 unity DC gain.
// Taps cover ages 4..9 and retain the original seven-pair audio alignment.
static int16_t Pdm8Fir[10][6] = {
  {0,0,0,16384,0,0},
  {392,-845,1734,15947,-1357,513},
  {764,-1671,3698,15034,-2374,933},
  {1078,-2403,5808,13699,-3030,1232},
  {1305,-2967,7967,12015,-3330,1394},
  {1416,-3294,10070,10070,-3294,1416},
  {1394,-3330,12015,7967,-2967,1305},
  {1232,-3030,13699,5808,-2403,1078},
  {933,-2374,15034,3698,-1671,764},
  {513,-1357,15947,1734,-845,392},
};
// Fractional-delay FIR for the 36 to 120 kHz PDM18 path, fitted over
// 0 to 15 kHz with extra weight at the top of the audio band. Each Q14
// phase has unity DC gain. Both channels start at an age of 12 PCM samples.
constexpr unsigned Pdm18FirTaps = 24;
constexpr unsigned Pdm18FirDelay = 12;
static int16_t Pdm18Fir[10][Pdm18FirTaps] = {
  {0,0,0,0,0,0,0,0,0,0,0,0,16384,0,0,0,0,0,0,0,0,0,0,0},
  {-5,11,-21,38,-63,99,-150,222,-327,495,-816,1789,16088,-1406,681,-410,264,-172,111,-69,41,-23,12,-5},
  {-9,21,-41,73,-121,191,-289,430,-637,973,-1635,3822,15279,-2449,1236,-754,490,-321,208,-130,78,-43,22,-10},
  {-13,30,-56,102,-168,266,-404,604,-900,1387,-2380,6005,14005,-3109,1626,-1006,658,-433,282,-177,106,-58,30,-13},
  {-15,35,-67,121,-200,317,-483,724,-1086,1692,-2970,8230,12342,-3392,1832,-1148,756,-500,327,-205,123,-68,35,-16},
  {-16,37,-71,128,-213,338,-517,778,-1173,1849,-3329,10381,10381,-3329,1849,-1173,778,-517,338,-213,128,-71,37,-16},
  {-16,35,-68,123,-205,327,-500,756,-1148,1832,-3392,12342,8230,-2970,1692,-1086,724,-483,317,-200,121,-67,35,-15},
  {-13,30,-58,106,-177,282,-433,658,-1006,1626,-3109,14005,6005,-2380,1387,-900,604,-404,266,-168,102,-56,30,-13},
  {-10,22,-43,78,-130,208,-321,490,-754,1236,-2449,15279,3822,-1635,973,-637,430,-289,191,-121,73,-41,21,-9},
  {-5,12,-23,41,-69,111,-172,264,-410,681,-1406,16088,1789,-816,495,-327,222,-150,99,-63,38,-21,11,-5},
};
static C6State c6Dsp;
static C6Work c6Work;
static C6Stereo c6StagedPair;
static bool c6PilotOnly;
static uint32_t c6MpxPhase,c6RdsPhase,c6RdsOffset,c6FrameSample;
static int32_t c6RdsCurrent,c6RdsStep,c6RdsInterpolated;
static int32_t c6FirLeft,c6FirRight;
static const uint8_t* c6Envelope;
// Completing a packet is deliberately separate from the final FIFO read.
// FrameWrite is published only after its index has been accepted.
static uint8_t* pcmRxTarget;
static uint8_t pcmRxFinishPending;
static uint16_t pcmRxGapBytes;
static uint8_t pcmRxGapFrames;
#if LIVE_ASM_PCM && defined(__XTENSA__)
static uint8_t pcmRxByte;
#else
static uint8_t pcmRxCachedCount,pcmRxByte;
static uint32_t pcmTxRuntimeBytes;
#endif
static bool pcmRxBytePending;

enum class PcmCreditStage : uint8_t { Idle, Count, Window, Decimal, Send };
static PcmCreditStage pcmCreditStage;
static uint32_t pcmCreditLimit, pcmCreditRemainder, pcmCreditNow;
static uint8_t pcmCreditPower, pcmCreditDigit, pcmCreditLength, pcmCreditAt;
static bool pcmCreditDigitsStarted;
static char pcmCreditLine[26] = "OK PCM CREDIT ";
static constexpr uint32_t pcmCreditPowers[10] = {
  1000000000u, 100000000u, 10000000u, 1000000u, 100000u,
  10000u, 1000u, 100u, 10u, 1u
};

static void resetPcmTx(bool flow) {
  pcmTxFrameRead = pcmTxFrameWrite = pcmTxExpectedIndex = pcmTxReceivedIndex = pcmTxPeakFrames = 0;
  pcmTxLostFrames=pcmTxDesyncBytes=0;
  pcmTxBodyOffset = pcmTxMagicOffset = pcmTxPairOffset = 0;
  pcmStopOffset = 0;
  pcmStopRequested = false;
  pcmTxSequenceStarted = false;
  pcmTxProtocolError = nullptr;
  pcmTxFifoErrors = pcmTxLastUartError = pcmTxWorstPairCycles = 0;
  pcmTxFlow = flow;
  pcmTxFlowReady = false;
  pcmTxGranted = pcmTxGrantAt = pcmTxPlayed = pcmTxPlayedSamples = 0;
  pcmTxLastCreditPoll = UINT32_MAX;
  pcmCreditLines = pcmCreditMaxGapMs = 0;
  txPcmMissed = txPcmUnderruns = txPcmTailUnderruns = txPcmMinQueued = 0;
  c6Dsp = {}; c6Dsp.phase=10; c6Work={}; c6MpxPhase=c6RdsPhase=c6RdsOffset=c6FrameSample=0;
  c6RdsCurrent=c6RdsStep=c6RdsInterpolated=0;
  pcmRxTarget = nullptr;
  pcmRxFinishPending = 0;
  pcmRxGapBytes=0;
  pcmRxGapFrames=0;
  pcmRxCachedCount = pcmRxByte = 0;
  pcmRxBytePending = false;
  pcmTxRuntimeBytes = 0;
  pcmCreditStage = PcmCreditStage::Idle;
  pcmCreditLimit = pcmCreditRemainder = pcmCreditNow = 0;
  pcmCreditPower = pcmCreditDigit = pcmCreditLength = pcmCreditAt = 0;
  pcmCreditDigitsStarted = false;
}

PCM_PDM_INLINE int16_t extendPcm12(uint16_t value) {
  return int16_t(int32_t(value ^ 0x800u) - 0x800);
}

PCM_PDM_INLINE int32_t pcmMul16(int32_t a, int32_t b) {
#if defined(__XTENSA__)
  int32_t product;
  asm("mul16s %0, %1, %2" : "=a"(product) : "a"(a), "a"(b));
  return product;
#else
  return a * b;
#endif
}

// PCM unpacking and pilot/RDS run on the same core as RF.
static bool IRAM_ATTR __attribute__((noinline)) c6StageSample() {
  if(pcmTxFrameRead==pcmTxFrameWrite) return false;
  const uint8_t* frame=pcmTxFrames[pcmTxFrameRead&(PcmTxQueueFrames-1u)];
  if(c6Dsp.phase>=10u){
    const uint8_t* a=frame+4u+3u*pcmTxPairOffset++;
    c6StagedPair={extendPcm12(uint16_t(a[0])|(uint16_t(a[1]&15u)<<8)),
                  extendPcm12((uint16_t(a[2])<<4)|(a[1]>>4))};
  }
  c6Envelope=frame+4u+PcmTxAudioSize;
  return true;
}

static void IRAM_ATTR __attribute__((noinline)) c6StartStagedFir() {
  uint32_t phase=c6Dsp.phase;
  if(phase>=10u){
    c6Dsp.at=(c6Dsp.at+1u)&(C6HistoryLength-1u);
    c6Dsp.history[c6Dsp.at]=c6Dsp.history[c6Dsp.at+C6HistoryLength]=c6StagedPair;
    phase-=10u;
  }
  c6Work.samples=&c6Dsp.history[c6Dsp.at+C6HistoryLength];
  c6Work.phase=uint8_t(phase);
  c6Work.filter=phase!=0u;
  c6Work.coeff=&Pdm8Fir[phase][0];
  c6Dsp.phase=phase+3u;
}
PCM_PDM_INLINE int16_t c6LimitMpx(int32_t mpx) {
  if(mpx>MpxQ4FullScale)mpx=MpxQ4FullScale;
  if(mpx<-MpxQ4FullScale)mpx=-MpxQ4FullScale;
  return int16_t(mpx);
}

PCM_PDM_INLINE int32_t c6MixPilotAndRds(const PdmMpxRow& row) {
  // The original HTML envelope needs more subcarrier deviation for the C6 RF receive path.
  const int32_t rds=(pcmMul16(c6RdsInterpolated,row.rds)*LIVE_TX_RDS_GAIN_Q1+256)>>9;
  c6RdsInterpolated+=c6RdsStep;
  if(++c6RdsPhase==12u)c6RdsPhase=0;
  if(++c6MpxPhase==120u)c6MpxPhase=0;
  return row.pilot+rds;
}

PCM_PDM_INLINE int16_t c6MixMpx(int32_t left,int32_t right) {
  c6PilotOnly=(left|right)==0;
  const PdmMpxRow& row=PdmMpx.rows[c6MpxPhase];
  const int32_t diff=(((left-right)>>1)*row.difference+4096)>>13;
  return c6LimitMpx(((left+right+diff)>>1)+c6MixPilotAndRds(row));
}

struct StereoPredistortion {
  int32_t currentDifference,previousDifference,olderDifference;
  int32_t currentDryQ1,previousDryQ1;
  int32_t bandInput1,bandInput2,bandOutput1,bandOutput2;
  int32_t lowBandOutput1,lowBandOutput2;
};

PCM_PDM_INLINE int32_t c6CorrectDifferenceBand(StereoPredistortion& state) {
  // Add a small 14 kHz band-pass correction to L-R. The section keeps Q8 state.
  constexpr int32_t BandGainQ36=-13789595;
  constexpr int32_t Feedback1Q28=358942894, Feedback2Q28=-214569850;
  // The small 500 Hz correction keeps Q12 state for the high-Q recursion.
  constexpr int32_t LowGainQ40=-7506116;
  constexpr int32_t LowFeedback1Q28=533197568, LowFeedback2Q28=-264944889;
  const int32_t input=state.currentDifference;
  const int32_t difference=input-state.bandInput2;
  const int64_t sum=int64_t(difference)*BandGainQ36+
                    int64_t(state.bandOutput1)*Feedback1Q28+
                    int64_t(state.bandOutput2)*Feedback2Q28;
  const int64_t lowSum=int64_t(difference)*LowGainQ40+
                       int64_t(state.lowBandOutput1)*LowFeedback1Q28+
                       int64_t(state.lowBandOutput2)*LowFeedback2Q28;
  const int32_t output=int32_t((sum+(int64_t(1)<<27))>>28);
  const int32_t lowOutput=int32_t((lowSum+(int64_t(1)<<27))>>28);
  state.bandInput2=state.bandInput1;
  state.bandInput1=input;
  state.bandOutput2=state.bandOutput1;
  state.bandOutput1=output;
  state.lowBandOutput2=state.lowBandOutput1;
  state.lowBandOutput1=lowOutput;
  return input+((output*16+lowOutput+2048)>>12);
}

PCM_PDM_INLINE void c6StagePredistortion(StereoPredistortion& state,int32_t left,int32_t right) {
  c6PilotOnly=(left|right)==0;
  state.currentDifference=(left-right)>>1;
  state.currentDryQ1=left+right+2*c6MixPilotAndRds(PdmMpx.rows[c6MpxPhase]);
}

static IRAM_ATTR __attribute__((noinline,optimize("O2")))
int32_t c6PredistortMpx(StereoPredistortion& state,bool damped,unsigned cells) {
  const int32_t current=cells==18u ? c6CorrectDifferenceBand(state) : state.currentDifference;
  const int32_t previous=state.previousDifference;
  const int32_t older=state.olderDifference;
  const uint32_t phase=c6MpxPhase>=2u ? c6MpxPhase-2u : c6MpxPhase+118u;
  const PdmMpxRow& row=PdmMpx.rows[phase];
  const auto& table=cells==18u ? Stereo18Mpx : cells==17u ? Stereo45Mpx : DampedStereo;
  const auto& calibrated=table.rows[phase];
  const int32_t difference=damped ? calibrated.difference : row.difference;
  const int32_t quadrature=damped ? calibrated.quadrature : row.stereoQuadrature;
  // The three-tap shelf approximates k² sin²(w) over the audio band.
  int32_t equalized=previous+((2*previous-current-older+16)>>5);
  // Calibrate the residual L−R phase slope for the selected stereo profile.
  if(damped){
    const int32_t correction=cells==18u ? 107 : cells==17u ? 212 : 0;
    equalized+=(correction*(current-older)+16384)>>15;
  }
  const int32_t stereo=(equalized*difference+(current-older)*quadrature+4096)>>13;
  const int32_t output=(state.previousDryQ1+stereo)>>1;
  state.olderDifference=previous;
  state.previousDifference=current;
  state.previousDryQ1=state.currentDryQ1;
  return c6LimitMpx(output);
}

template<unsigned Start,unsigned Count>
static __attribute__((always_inline)) inline void c6FirPartBody() {
  int32_t left=Start ? c6FirLeft : 512;
  int32_t right=Start ? c6FirRight : 512;
  const C6Stereo* newest=c6Work.samples-4;
  for (unsigned tap=Start;tap<Start+Count;++tap) {
    const C6Stereo& sample=*(newest-tap);
    left+=pcmMul16(sample.left,c6Work.coeff[tap]);
    right+=pcmMul16(sample.right,c6Work.coeff[tap]);
  }
  c6FirLeft=left;
  c6FirRight=right;
}

template<unsigned Start,unsigned Count>
static __attribute__((noinline,optimize("O2"))) void c6FirPart() {
  c6FirPartBody<Start,Count>();
}

template<>
LIVE_IRAM_SECTION("fir0") __attribute__((noinline,optimize("O2")))
void c6FirPart<0,3>() {
  c6FirPartBody<0,3>();
}

template<>
LIVE_IRAM_SECTION("fir3") __attribute__((noinline,optimize("O2")))
void c6FirPart<3,3>() {
  c6FirPartBody<3,3>();
}

LIVE_IRAM_SECTION("fir18") __attribute__((noinline,optimize("O2")))
void c6FirPdm18() {
  if(!c6Work.phase){
    const C6Stereo sample=*(c6Work.samples-Pdm18FirDelay);
    c6FirLeft=int32_t(sample.left)*16384+512;
    c6FirRight=int32_t(sample.right)*16384+512;
    return;
  }
  const int16_t* coefficients=Pdm18Fir[c6Work.phase];
  int32_t left=512,right=512;
#pragma GCC unroll 24
  for(unsigned tap=0;tap<Pdm18FirTaps;++tap){
    const C6Stereo& sample=*(c6Work.samples-tap);
    left+=pcmMul16(sample.left,coefficients[tap]);
    right+=pcmMul16(sample.right,coefficients[tap]);
  }
  c6FirLeft=left;
  c6FirRight=right;
}

static int16_t IRAM_ATTR __attribute__((noinline)) pdmRenderMpx() {
  int32_t left,right;
  if(c6Work.filter){
    const C6Stereo* newest=c6Work.samples-4;
    const int16_t* c=c6Work.coeff;
    left=right=512;
#if defined(__XTENSA__)
    static_assert(sizeof(C6Stereo)==sizeof(uint32_t));
    const C6Stereo* oldest=newest-5;
    uint32_t sample,coefficient,product;
    asm volatile(
      ".irp t,0,1,2,3,4,5\n\t"
      "l32i %[sample],%[audio],(5-\\t)*4\n\t"
      "l16ui %[coefficient],%[fir],\\t*2\n\t"
      "mul16s %[product],%[sample],%[coefficient]\n\t"
      "srai %[sample],%[sample],16\n\t"
      "add %[left],%[left],%[product]\n\t"
      "mul16s %[product],%[sample],%[coefficient]\n\t"
      "add %[right],%[right],%[product]\n\t"
      ".endr\n\t"
      : [left] "+&a"(left), [right] "+&a"(right), [sample] "=&a"(sample),
        [coefficient] "=&a"(coefficient), [product] "=&a"(product)
      : [audio] "a"(oldest), [fir] "a"(c)
      : "memory");
#else
    for(unsigned tap=0;tap<6u;++tap){
      const C6Stereo& sample=*(newest-tap);
      left+=pcmMul16(sample.left,c[tap]);
      right+=pcmMul16(sample.right,c[tap]);
    }
#endif
    left>>=10;right>>=10;
  }else{
    const C6Stereo& delayed=c6Work.samples[-7];
    left=int32_t(delayed.left)*16;right=int32_t(delayed.right)*16;
  }
  return c6MixMpx(left,right);
}
// LP's RDS state is reproduced by the published c6_pcm_tx_dsp.h mix().
// Reload the envelope in its own earlier slot to keep the mixer bounded.
PCM_PDM_INLINE void c6EnvelopeStep() {
  if(c6RdsPhase==0u){
    const int32_t prev=c6RdsCurrent;
    c6RdsCurrent=int8_t(c6Envelope[c6RdsOffset]);
    c6RdsStep=c6RdsCurrent-prev;c6RdsInterpolated=prev*12;
    if(++c6RdsOffset==PcmTxRdsSize)c6RdsOffset=0;
  }
}
PCM_PDM_INLINE void c6PublishSample() {
  if(++c6FrameSample==PcmTxMpxPerFrame){
    c6FrameSample=0;pcmTxPairOffset=0;++pcmTxFrameRead;
  }
}
PCM_PDM_INLINE int16_t c6FirstSample(){
  if(!c6StageSample())return 0;
  c6StartStagedFir();
  c6EnvelopeStep();const int16_t sample=pdmRenderMpx();c6PublishSample();return sample;
}
PCM_PDM_INLINE bool pcmRxFinishStep() {
  // Header completion is intentionally two additional bounded jobs. The
  // final T byte no longer performs permission checks and address setup in
  // the same scheduling slot as a cheap P/C/M byte.
  if (pcmRxFinishPending == 3u) {
    if (pcmTxFlow && pcmTxFrameWrite+pcmTxLostFrames == pcmTxGranted) {
      pcmTxProtocolError = "TX_PCM_CREDIT";
      pcmRxFinishPending = 0;
      return true;
    }
    if (pcmTxFrameWrite - pcmTxFrameRead >= PcmTxQueueFrames) {
      pcmTxProtocolError = "TX_PCM_QUEUE";
      pcmRxFinishPending = 0;
      return true;
    }
    pcmRxFinishPending = 4u;
    return true;
  }
  if (pcmRxFinishPending == 4u) {
    pcmRxTarget = pcmTxFrames[pcmTxFrameWrite & (PcmTxQueueFrames - 1u)];
    pcmTxReceivedIndex = 0;
    pcmRxFinishPending = 0;
    return true;
  }
  if (pcmRxFinishPending == 1u) {
    if (pcmTxSequenceStarted && pcmTxReceivedIndex != pcmTxExpectedIndex) {
      const uint32_t difference=pcmTxReceivedIndex-pcmTxExpectedIndex;
      if (difference>PcmTxQueueFrames*PcmTxSamplesPerFrame) {
        pcmRxFinishPending=0;
        ++pcmTxDesyncBytes;
        return true;
      }
      pcmRxGapBytes=uint16_t(difference);
      pcmRxGapFrames=0;
      pcmRxFinishPending=5u;
      return true;
    }
    pcmTxSequenceStarted = true;
    pcmTxExpectedIndex = pcmTxReceivedIndex + PcmTxSamplesPerFrame;
    pcmRxFinishPending = 2u;
    return true;
  }
  if (pcmRxFinishPending == 5u) {
    if (pcmRxGapBytes>=PcmTxSamplesPerFrame) {
      pcmRxGapBytes-=PcmTxSamplesPerFrame;
      ++pcmRxGapFrames;
      return true;
    }
    if (pcmRxGapBytes ||
        (pcmTxFlow && pcmTxFrameWrite+pcmTxLostFrames+pcmRxGapFrames>=pcmTxGranted)) {
      ++pcmTxDesyncBytes;
      pcmRxFinishPending=0;
      return true;
    }
    pcmTxLostFrames+=pcmRxGapFrames;
    txPcmMissed+=pcmRxGapFrames;
    pcmTxExpectedIndex=pcmTxReceivedIndex+PcmTxSamplesPerFrame;
    pcmRxFinishPending=2u;
    return true;
  }
  if (pcmRxFinishPending == 2u) {
    memw();
    const uint32_t queued = ++pcmTxFrameWrite - pcmTxFrameRead;
    head += PcmTxMpxPerFrame;
    if (queued > pcmTxPeakFrames) pcmTxPeakFrames = queued;
    pcmRxFinishPending = 0;
    return true;
  }
  return false;
}

PCM_PDM_INLINE void pcmAcceptByteSlice(uint8_t byte) {
  if (pcmTxProtocolError) return;
  if (pcmTxMagicOffset < 4u) {
    if (!pcmTxMagicOffset && (pcmStopOffset || byte == 'S')) {
      constexpr char stop[] = "STOP";
      if (pcmStopOffset == 4u && byte == '\r') return;
      if (pcmStopOffset == 4u && byte == '\n') {
        pcmStopRequested = true;
        pcmStopOffset = 0;
        return;
      }
      if (pcmStopOffset < 4u && byte == stop[pcmStopOffset]) {
        ++pcmStopOffset;
        return;
      }
      pcmStopOffset = 0;
    }
    // Immediate packed magic, no indexed constant-table load on this path.
    const uint8_t expected = uint8_t(0x544d4350u >> (8u * pcmTxMagicOffset));
    if (byte != expected) {
      pcmTxMagicOffset = byte == uint8_t('P') ? 1u : 0u;
      if (pcmTxSequenceStarted) ++pcmTxDesyncBytes;
      return;
    }
    if (++pcmTxMagicOffset == 4u) pcmRxFinishPending = 3u;
    return;
  }
  const uint16_t offset = pcmTxBodyOffset;
  pcmRxTarget[offset] = byte;
  if (offset < 4u) pcmTxReceivedIndex |= uint32_t(byte) << (offset * 8u);
  if (++pcmTxBodyOffset != PcmTxBodySize) return;
  pcmTxMagicOffset = 0;
  pcmTxBodyOffset = 0;
  pcmRxFinishPending = 1u;
}

template<bool DeferFifoRead=false>
PCM_PDM_INLINE bool pcmUartRuntimeStep() {
  if (pcmTxProtocolError) return false;
  if (pcmRxFinishPending) return pcmRxFinishStep();
  if (pcmRxBytePending) {
    pcmRxBytePending = false;
    pcmAcceptByteSlice(pcmRxByte);
    return true;
  }
#if LIVE_ASM_PCM && defined(__XTENSA__)
  uint32_t progress;
  asm("l32i %0,%1,0" : "=a"(progress) : "a"(&pcmRxProgress),"m"(pcmRxProgress));
  uint32_t available=(progress>>16)&255u;
  if (!available) {
    available=fifoCount();
    if (!available) return false;
    if constexpr (DeferFifoRead) {
      pcmRxCachedCount=uint8_t(available);
      return true;
    }
    progress|=available<<16;
  }
  const uint32_t next=progress-0x10000u;
  const uint32_t offset=progress&65535u;
  // A nonzero body offset requires a complete frame marker. Its index and
  // final byte stay on the parser path that publishes the frame.
  if (offset-4u<PcmTxBodySize-5u) {
    uint8_t* const destination=pcmRxTarget+offset;
    uint32_t tmp;
    asm volatile("l32i %[tmp],%[state],4\n\taddi %[tmp],%[tmp],1\n\ts32i %[tmp],%[state],4\n\t"
                 "memw\n\tl32i %[tmp],%[fifo],0\n\ts8i %[tmp],%[out],0\n\ts32i %[progress],%[state],0"
      : [tmp] "=&a"(tmp), "+m"(pcmRxProgress)
      : [fifo] "a"(UART_FIFO), [out] "a"(destination), [progress] "a"(next+1u), [state] "a"(&pcmRxProgress)
      : "memory");
  } else {
    pcmRxCachedCount=uint8_t(available-1u);
    pcmRxByte=uint8_t(rd32(UART_FIFO));
    pcmRxBytePending=true;
    ++pcmTxRuntimeBytes;
  }
#else
  if(!pcmRxCachedCount){
    pcmRxCachedCount=fifoCount();
    if (!pcmRxCachedCount) return false;
    if constexpr (DeferFifoRead) return true;
  }
  --pcmRxCachedCount;
  const uint8_t byte=uint8_t(rd32(UART_FIFO));
  ++pcmTxRuntimeBytes;
  // Common audio bytes consume a single job. Retain bounded separate parse
  // and publication for marker, sequence index and packet-end work.
  if(pcmTxMagicOffset==4u&&pcmTxBodyOffset>=4u&&pcmTxBodyOffset+1u<PcmTxBodySize){
    pcmRxTarget[pcmTxBodyOffset++]=byte;
  }else{
    pcmRxByte=byte;
    pcmRxBytePending=true;
  }
#endif
  return true;
}

PCM_PDM_INLINE bool pcmUartErrorStep() {
  const uint32_t errors = rd32(UART_INT_RAW) &
      (UART_RX_OVERFLOW_RAW | UART_RX_FRAME_RAW | UART_RX_PARITY_RAW);
  if (!errors) return false;
  wr32(UART_INT_CLR, errors);
  ++pcmTxFifoErrors;
  pcmTxLastUartError = errors;
  pcmTxMagicOffset=0;
  pcmTxBodyOffset=0;
  pcmRxFinishPending=0;
  pcmRxBytePending=false;
  pcmRxCachedCount=0;
  uartFlushRx();
  return true;
}

// Priority for real grants, not idle polling. Leave a partially written line
// intact across windows. Even when the four-frame batching threshold has not
// been reached, refill as soon as one slot opens at low outstanding credit.
template<bool Prefill=false>
PCM_PDM_INLINE bool pcmCreditDue(uint32_t now) {
  if (!pcmTxFlowReady) return false;
  if (pcmCreditStage != PcmCreditStage::Idle) return true;
  if (now == pcmTxLastCreditPoll) return false;
  return !pcmCreditLines || tail - pcmTxPlayedSamples >= PcmTxMpxPerFrame ||
    (pcmTxGranted - pcmTxFrameWrite - pcmTxLostFrames <= PcmCreditLowWater && pcmCreditCandidate<Prefill>() != pcmTxGranted) ||
    now - pcmTxGrantAt >= PcmTxFlowRefreshMs;
}

// No division: a decimal digit consumes at most nine subtraction slices.
// No line-sized UART burst: sending consumes one byte per invocation.
template<bool Prefill=false>
PCM_PDM_INLINE bool pcmCreditStep(uint32_t now) {
  switch (pcmCreditStage) {
    case PcmCreditStage::Idle:
      if (!pcmCreditDue<Prefill>(now)) return false;
      pcmTxLastCreditPoll = now;
      pcmCreditNow = now;
      pcmCreditStage = PcmCreditStage::Count;
      return true;
    case PcmCreditStage::Count:
      if (tail - pcmTxPlayedSamples >= PcmTxMpxPerFrame) {
        ++pcmTxPlayed;
        pcmTxPlayedSamples += PcmTxMpxPerFrame;
        return true;
      }
      pcmCreditStage = PcmCreditStage::Window;
      return true;
    case PcmCreditStage::Window: {
      pcmCreditLimit = pcmCreditCandidate<Prefill>();
      const uint32_t increase = pcmCreditLimit - pcmTxGranted;
      const bool urgent = increase && pcmTxGranted - pcmTxFrameWrite - pcmTxLostFrames <= PcmCreditLowWater;
      if (pcmCreditLines && !urgent && increase < PcmTxFlowStep &&
          pcmCreditNow - pcmTxGrantAt < PcmTxFlowRefreshMs) {
        pcmCreditStage = PcmCreditStage::Idle;
        return true;
      }
      pcmCreditRemainder = pcmCreditLimit;
      pcmCreditPower = pcmCreditDigit = 0;
      pcmCreditLength = 14;
      pcmCreditDigitsStarted = false;
      pcmCreditStage = PcmCreditStage::Decimal;
      return true;
    }
    case PcmCreditStage::Decimal: {
      const uint32_t power = pcmCreditPowers[pcmCreditPower];
      if (pcmCreditRemainder >= power) {
        pcmCreditRemainder -= power;
        ++pcmCreditDigit;
        return true;
      }
      if (pcmCreditDigit || pcmCreditDigitsStarted || pcmCreditPower == 9u) {
        pcmCreditLine[pcmCreditLength++] = char('0' + pcmCreditDigit);
        pcmCreditDigitsStarted = true;
      }
      pcmCreditDigit = 0;
      if (++pcmCreditPower == 10u) {
        pcmCreditLine[pcmCreditLength++] = '\n';
        pcmCreditAt = 0;
        pcmCreditStage = PcmCreditStage::Send;
      }
      return true;
    }
    case PcmCreditStage::Send:
      if (!uartSend(uint8_t(pcmCreditLine[pcmCreditAt]))) return false;
      if (++pcmCreditAt == pcmCreditLength) {
        // Publish with the newline. A fast peer may start its next packet
        // before a lower-priority credit job gets another service slot.
        pcmTxGranted = pcmCreditLimit;
        if (pcmCreditLines) {
          const uint32_t gap = now - pcmTxGrantAt;
          if (gap > pcmCreditMaxGapMs) pcmCreditMaxGapMs = gap;
        }
        ++pcmCreditLines;
        pcmTxGrantAt = now;
        pcmCreditStage = PcmCreditStage::Idle;
      }
      return true;
  }
  return false;
}

#undef PCM_PDM_INLINE
