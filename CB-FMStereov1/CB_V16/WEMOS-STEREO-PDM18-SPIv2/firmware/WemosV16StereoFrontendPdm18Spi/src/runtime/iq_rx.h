#pragma once

#ifndef LIVE_RX_MPX3
#define LIVE_RX_MPX3 0
#endif
#ifndef LIVE_RX_IQ_WINDOW
#if LIVE_RX_MPX3 || !LIVE_RX_WIDE_CAPTURE
#define LIVE_RX_IQ_WINDOW 32
#else
#define LIVE_RX_IQ_WINDOW 64
#endif
#endif
#ifndef LIVE_RX_PACE_UART
#define LIVE_RX_PACE_UART 1
#endif
#ifndef LIVE_RX_WIDE_CAPTURE
#define LIVE_RX_WIDE_CAPTURE (!LIVE_RX_MPX3 && LIVE_PCM_RX_FAST)
#endif
#ifndef LIVE_RX_IQ_MODE1
#define LIVE_RX_IQ_MODE1 (!LIVE_RX_MPX3 && LIVE_RX_WIDE_CAPTURE)
#endif
constexpr uint32_t iqCtrl = 0x6000057Cu;
constexpr uint32_t iqSumI = 0x600005DCu;
constexpr uint32_t iqSumQ = 0x600005E0u;
constexpr uint32_t iqMask = 0xFFFA0001u;
constexpr uint32_t iqDone = 0x80000000u;
constexpr uint32_t iqMode1 = 1u << 18;
constexpr int32_t iqWindow = LIVE_RX_IQ_WINDOW;
static_assert(iqWindow >= 32 && iqWindow <= 1024);

static inline __attribute__((always_inline)) bool advanceIqPhase(uint8_t& phase, uint8_t decimation) {
  if (++phase == decimation) {
    phase = 0;
    return true;
  }
  return !LIVE_RX_MPX3 && LIVE_RX_WIDE_CAPTURE && phase == 3;
}
constexpr uint8_t frameCount = 8;
constexpr uint16_t headerSize = 4 + 4 + 2;
constexpr uint8_t hqMpxHalfTaps = 24;
#if LIVE_RX_MPX3
constexpr uint16_t wireSamples = 128;
constexpr uint16_t wireFrameSize = headerSize + wireSamples;
static_assert(wireFrameSize == 138);
#else
constexpr uint32_t iqRate = LIVE_RX_WIDE_CAPTURE ? 300000u : 240000u;
constexpr uint8_t iqSlots = LIVE_RX_WIDE_CAPTURE ? 5u : 2u;
constexpr uint8_t iqFilterTaps = LIVE_RX_WIDE_CAPTURE ? 31u : 2 * hqMpxHalfTaps + 1;
constexpr uint32_t pcmRxRate = 40000;
constexpr uint16_t pcmRxPairs = 120;
constexpr uint8_t pcmRxRdsBytes = 30;
constexpr uint16_t pcmRxRdsOffset = headerSize + 3u * pcmRxPairs;
constexpr uint16_t pcmRxFrameSize = pcmRxRdsOffset + pcmRxRdsBytes;
static_assert(pcmRxFrameSize == 400);
constexpr uint16_t wireSamples = pcmRxPairs;
constexpr uint16_t wireFrameSize = pcmRxFrameSize;
#endif

enum class RxMode : uint8_t { Hq, Robust, Mono };
struct Profile {
  const char* name;
  RxMode mode;
#if LIVE_RX_MPX3
  uint32_t iqRate;
  uint32_t audioRate;
  const int16_t* taps;
  uint8_t halfTaps;
  uint8_t decimation;
#endif
};

#if LIVE_RX_MPX3
constexpr int16_t robustTaps[] = {0, 22, 7, -66, -40, 140, 127, -239, -314, 353, 681, -459, -1496, 535, 5128, 7626};
constexpr int16_t monoTaps[] = {3, -2, -21, -57, -106, -151, -167, -120, 21, 275, 637, 1074, 1528, 1927, 2201, 2300};
constexpr Profile profiles[] = {
  {"HQ", RxMode::Hq, 240000, 120000, nullptr, hqMpxHalfTaps, 2},
  {"ROBUST", RxMode::Robust, 192000, 96000, robustTaps, 15, 2},
  {"MONO", RxMode::Mono, 192000, 48000, monoTaps, 15, 4},
};
#else
constexpr Profile profiles[] = {
  {"HQ", RxMode::Hq},
  {"ROBUST", RxMode::Robust},
  {"MONO", RxMode::Mono},
};
#endif

struct Stats {
  uint32_t captured;
  uint32_t skipped;
  uint32_t timeouts;
  uint32_t samples;
  uint32_t sent;
  uint32_t invalid;
  uint32_t queueDrops;
  uint32_t maxLate;
  uint32_t pcmPairs;
  uint32_t pcmFrames;
  uint32_t pcmLockedFrames;
  uint32_t pcmDspPeak;
  uint32_t iqUnconfirmed;
};

uint8_t frames[frameCount][wireFrameSize];
constexpr uint16_t angles[257] = {
  0, 41, 81, 122, 163, 204, 244, 285, 326, 367, 407, 448, 489, 529,
  570, 610, 651, 692, 732, 773, 813, 854, 894, 935, 975, 1015, 1056, 1096,
  1136, 1177, 1217, 1257, 1297, 1337, 1377, 1417, 1457, 1497, 1537, 1577, 1617, 1656,
  1696, 1736, 1775, 1815, 1854, 1894, 1933, 1973, 2012, 2051, 2090, 2129, 2168, 2207,
  2246, 2285, 2324, 2363, 2401, 2440, 2478, 2517, 2555, 2594, 2632, 2670, 2708, 2746,
  2784, 2822, 2860, 2897, 2935, 2973, 3010, 3047, 3085, 3122, 3159, 3196, 3233, 3270,
  3307, 3344, 3380, 3417, 3453, 3490, 3526, 3562, 3599, 3635, 3670, 3706, 3742, 3778,
  3813, 3849, 3884, 3920, 3955, 3990, 4025, 4060, 4095, 4129, 4164, 4199, 4233, 4267,
  4302, 4336, 4370, 4404, 4438, 4471, 4505, 4539, 4572, 4605, 4639, 4672, 4705, 4738,
  4771, 4803, 4836, 4869, 4901, 4933, 4966, 4998, 5030, 5062, 5094, 5125, 5157, 5188,
  5220, 5251, 5282, 5313, 5344, 5375, 5406, 5437, 5467, 5498, 5528, 5559, 5589, 5619,
  5649, 5679, 5708, 5738, 5768, 5797, 5826, 5856, 5885, 5914, 5943, 5972, 6000, 6029,
  6058, 6086, 6114, 6142, 6171, 6199, 6227, 6254, 6282, 6310, 6337, 6365, 6392, 6419,
  6446, 6473, 6500, 6527, 6554, 6580, 6607, 6633, 6660, 6686, 6712, 6738, 6764, 6790,
  6815, 6841, 6867, 6892, 6917, 6943, 6968, 6993, 7018, 7043, 7068, 7092, 7117, 7141,
  7166, 7190, 7214, 7238, 7262, 7286, 7310, 7334, 7358, 7381, 7405, 7428, 7451, 7475,
  7498, 7521, 7544, 7566, 7589, 7612, 7635, 7657, 7679, 7702, 7724, 7746, 7768, 7790,
  7812, 7834, 7856, 7877, 7899, 7920, 7942, 7963, 7984, 8005, 8026, 8047, 8068, 8089,
  8110, 8131, 8151, 8172, 8192,
};
uint32_t reciprocals[256];
int32_t filterHistory[256];

static inline __attribute__((always_inline)) uint32_t cycles() {
  uint32_t result;
  asm volatile("rsr %0, ccount" : "=a"(result));
  return result;
}

static inline __attribute__((always_inline)) uint32_t readRegister(uint32_t address) {
  return *reinterpret_cast<volatile uint32_t*>(address);
}

static inline __attribute__((always_inline)) void writeRegister(uint32_t address, uint32_t value) {
  *reinterpret_cast<volatile uint32_t*>(address) = value;
}

static inline __attribute__((always_inline)) bool readIqSums(uint32_t start, uint32_t budget,
                                                           int32_t& i, int32_t& q) {
  uint32_t control;
  do {
    control = readRegister(iqCtrl);
  } while (!(control & iqDone) && cycles() - start < budget);
  if (!(control & iqDone)) return false;
  i = static_cast<int32_t>(readRegister(iqSumI));
  q = static_cast<int32_t>(readRegister(iqSumQ));
  return true;
}

static inline __attribute__((always_inline)) void pushHistory(
    int32_t value, uint8_t& index, uint8_t& count, uint8_t taps) {
  index = (index + 1) & 127;
  filterHistory[index] = value;
  filterHistory[index + 128] = value;
  if (count < taps) ++count;
}

// Q14 compensation at 240 kS/s, before 2:1 decimation. Preserve the
// original DC and pilot gain while correcting the upper stereo sideband.
static inline __attribute__((always_inline)) int32_t filterHqMpx(const int32_t* newest) {
  const int32_t* center = newest - hqMpxHalfTaps;
  return 8066 * center[0]
       + 5186 * (center[-1] + center[1])
       + 113  * (center[-2] + center[2])
       - 1677 * (center[-3] + center[3])
       - 125  * (center[-4] + center[4])
       + 935  * (center[-5] + center[5])
       + 144  * (center[-6] + center[6])
       - 555  * (center[-7] + center[7])
       - 118  * (center[-8] + center[8])
       + 333  * (center[-9] + center[9])
       + 91   * (center[-10] + center[10])
       - 169  * (center[-11] + center[11])
       - 104  * (center[-18] + center[18])
       + 118  * (center[-20] + center[20])
       - 112  * (center[-22] + center[22])
       + 99   * (center[-24] + center[24]);
}

static void prepareTables() {
  for (uint32_t i = 0; i < 256; ++i) {
    reciprocals[i] = (1u << 24) / (256 + i);
  }
}

// Conjugate-product phase. The lookup tables avoid floating point and division
// on the acquisition path. One turn equals 65536 phase units.
static inline __attribute__((always_inline)) int32_t discriminate(int32_t i, int32_t q, int32_t pi, int32_t pq) {
  const int32_t dot = i * pi + q * pq;
  const int32_t cross = q * pi - i * pq;
  const uint32_t a = dot < 0 ? -dot : dot;
  const uint32_t b = cross < 0 ? -cross : cross;
  const uint32_t large = a >= b ? a : b;
  if (!large) return 0;
  const uint32_t small = a >= b ? b : a;
  const uint32_t shift = __builtin_clz(large);
  const uint32_t normalized = large << shift;
  const uint32_t ratio = (((small << shift) >> 16) * reciprocals[(normalized >> 23) - 256]) >> 23;
  int32_t angle = angles[ratio > 256 ? 256 : ratio];
  if (b > a) angle = 16384 - angle;
  if (dot < 0) angle = 32768 - angle;
  return cross < 0 ? -angle : angle;
}

#if LIVE_RX_MPX3
#include "mpx_rx_wire.h"
#else
#include "pcm_rx_wire.h"
#if LIVE_RX_WIDE_CAPTURE
#include "iq_channel.h"
#endif
#endif
#include "rx_commands.h"

// The estimator captures the next I/Q window while the previous sample
// is decoded. Recalculate the IQ cadence from the measured CPU clock.
static void IRAM_ATTR runReceiver(const Profile& requested, Stats& stats, uint32_t clockHz) {
#if LIVE_RX_MPX3
  const uint32_t cadence = requested.iqRate;
  const uint8_t decimation = requested.decimation;
  const uint8_t taps = requested.halfTaps * 2 + 1;
  const int32_t scale = (128u * cadence + 37500u) / 75000u;
  const uint16_t uartPaceLimit = wireSamples * decimation;
  uint16_t uartPhase = 0;
  uint16_t fill = 0;
#else
  pcmReceiver.reset(requested, clockHz);
  constexpr uint32_t cadence = iqRate;
  constexpr uint8_t decimation = iqSlots;
  constexpr uint8_t taps = iqFilterTaps;
  uint8_t uartPhase = 0;
#endif
  const uint32_t period = clockHz / cadence;
  const uint32_t remainder = clockHz % cadence;
  uint32_t fractional = 0;
  uint32_t deadline = cycles() + 160;
  uint32_t sampleIndex = 0;
  uint32_t priorIndex = 0;
  uint8_t phase = 0;
  uint8_t writeFrame = 0, readFrame = 0;
  uint16_t send = 0;
  uint8_t history = 0, historyValid = 0;
  int32_t i = 0, q = 0, oldI = 0, oldQ = 0;
  int32_t dcI = 0, dcQ = 0, frequencyDc = 0;
  int32_t lastMpx = 0;
  int32_t signalQ4 = 0;
#if !LIVE_RX_MPX3 && LIVE_RX_WIDE_CAPTURE
  ComplexChannel channel{};
#endif

  bool haveSlot = false, badGroup = false;
  bool previous = false, previousOutput = false, phaseValid = false;
  uint32_t watchdog = 0;
  uint32_t maxLate = 0;

  writeRegister(iqCtrl, readRegister(iqCtrl) | 1u);
  const uint32_t estimator = (readRegister(iqCtrl) & (iqMask & ~iqDone)) |
      ((iqWindow - 1u) << 2) | (LIVE_RX_IQ_MODE1 ? iqMode1 : 0) | 1u;

  while (!pcmRxCommands.poll()) {
    while (static_cast<int32_t>(cycles() - deadline) < 0) {}
    uint32_t now = cycles();
    if (static_cast<int32_t>(now - deadline) > static_cast<int32_t>(period / 3)) {
#if !LIVE_RX_MPX3
      pcmReceiver.finish(readFrame, writeFrame, stats);
#endif
      if (haveSlot) {
        pushHistory(lastMpx, history, historyValid, taps);
#if LIVE_RX_PREDEC_RDS
        pcmReceiver.pushRds(0);
#endif
      }
      if (previousOutput) {
#if LIVE_RX_MPX3
        appendMpxFrame(priorIndex, mpxInvalid, signalQ4 >> 4, readFrame, writeFrame, fill, stats);
#else
        pcmReceiver.append(0, false, signalQ4 >> 4, readFrame, writeFrame, stats);
#endif
        previousOutput = false;
      }
      do {
        ++stats.skipped;
#if LIVE_RX_MPX3
        if (LIVE_RX_PACE_UART) {
          // Retain at most one byte of credit when an IQ slot is missed.
          uartPhase += wireFrameSize;
          if (uartPhase >= 2 * uartPaceLimit) uartPhase -= uartPaceLimit;
        }
#endif
        pushHistory(lastMpx, history, historyValid, taps);
#if LIVE_RX_PREDEC_RDS
        pcmReceiver.pushRds(0);
#endif
        if (advanceIqPhase(phase, decimation)) {
#if LIVE_RX_MPX3
          appendMpxFrame(sampleIndex, mpxInvalid, signalQ4 >> 4, readFrame, writeFrame, fill, stats);
#else
          pcmReceiver.append(0, false, signalQ4 >> 4, readFrame, writeFrame, stats);
#endif
          ++sampleIndex;
        }
        deadline += period;
        fractional += remainder;
        if (fractional >= cadence) {
          fractional -= cadence;
          ++deadline;
        }
      } while (static_cast<int32_t>(now - deadline) >= 0);
      haveSlot = false;
      badGroup = true;
      phaseValid = false;
      continue;
    }
    uint32_t late = now - deadline;
    if (late > maxLate) maxLate = late;

    // DONE may still describe the preceding measurement. Observe it low at
    // rearm, before the overlapping DSP can hide the busy interval.
    const bool wasReset = !(readRegister(iqCtrl) & iqDone);
    writeRegister(iqCtrl, estimator | 2u);
    const bool sawBusy = wasReset || !(readRegister(iqCtrl) & iqDone);
#if !LIVE_RX_MPX3
    if (!previousOutput) pcmReceiver.finish(readFrame, writeFrame, stats);
#endif
    if (haveSlot) {
#if LIVE_RX_PREDEC_RDS
      int32_t rdsSample = 0;
#endif
      if (phase == 1 || (!LIVE_RX_MPX3 && LIVE_RX_WIDE_CAPTURE && phase == 4)) {
        badGroup = false;
      }
      if (previous) {
        dcI += (i * 65536 - dcI) >> 12;
        dcQ += (q * 65536 - dcQ) >> 12;
        int32_t ci = i - (dcI >> 16);
        int32_t cq = q - (dcQ >> 16);
#if !LIVE_RX_MPX3 && LIVE_RX_WIDE_CAPTURE
        channel.push(ci, cq);
#endif
        if (previousOutput && (priorIndex & 7u) == 0) {
          const int32_t magnitude = (ci<0?-ci:ci) + (cq<0?-cq:cq);
          signalQ4 += (magnitude > 30000 ? 30000 : magnitude) - (signalQ4 >> 4);
        }
        if (phaseValid) {
          const int32_t value = discriminate(ci, cq, oldI, oldQ);
          // Phase is modulo one turn. Center before subtracting so that a
          // crossing of the discriminator's wrap point cannot add a full turn.
          const int32_t centered = int16_t(uint16_t(value - (frequencyDc >> 12)));
          frequencyDc += (centered * 4096 - (frequencyDc & 4095)) >> 13;
          frequencyDc = int32_t(uint32_t(frequencyDc) << 4) >> 4;
          lastMpx = int16_t(uint16_t(value - (frequencyDc >> 12)));
#if LIVE_RX_PREDEC_RDS
          rdsSample = lastMpx;
#endif
        } else {
          badGroup = true;
        }
        oldI = ci;
        oldQ = cq;
      } else {
        badGroup = true;
      }
      phaseValid = previous;
      // Advance the decoder timeline through IQ gaps using an invalid sample.
      pushHistory(lastMpx, history, historyValid, taps);
#if LIVE_RX_PREDEC_RDS
      pcmReceiver.pushRds(rdsSample);
#endif
      if (previousOutput) {
        const bool valid = !badGroup && historyValid == taps;
#if LIVE_RX_MPX3
        const uint8_t output = valid ? quantizeMpx(&filterHistory[history + 128], requested, scale) : mpxInvalid;
        appendMpxFrame(priorIndex, output, signalQ4 >> 4, readFrame, writeFrame, fill, stats);
#elif LIVE_RX_WIDE_CAPTURE
        const int32_t filtered = valid ? channelMpx(&filterHistory[history + 128], phase == 3) : 0;
        pcmReceiver.prepare((5 * (filtered >> 14)) >> 1, valid, signalQ4 >> 4, stats);
#else
        const int32_t filtered = valid ? filterHqMpx(&filterHistory[history + 128]) : 0;
        pcmReceiver.prepare(2 * (filtered >> 14), valid, signalQ4 >> 4, stats);
#endif
      }
    }

    bool uartSlot = true;
    if (LIVE_RX_PACE_UART) {
#if LIVE_RX_MPX3
      // Spread 138 bytes over the IQ ticks that produced the 128 samples.
      uartPhase += wireFrameSize;
      if (readFrame == writeFrame) uartPhase &= uartPaceLimit - 1;
      uartSlot = uartPhase >= uartPaceLimit;
#else
      // Allow 140,000 bytes/s for the 133,333-byte/s PCMR stream.
      uartPhase += 7;
      uartSlot = uartPhase >= cadence / 20000;
      if (uartSlot) uartPhase -= cadence / 20000;
#endif
    }
    if (uartSlot && readFrame != writeFrame && uartSend(frames[readFrame][send])) {
#if LIVE_RX_MPX3
      if (LIVE_RX_PACE_UART) uartPhase -= uartPaceLimit;
#endif
      ++send;
      if (send == wireFrameSize) {
        send = 0;
        readFrame = (readFrame + 1) & (frameCount - 1);
        stats.sent += wireSamples;
      }
    }
#if LIVE_RX_MPX3
    if (LIVE_RX_PACE_UART && uartPhase >= 2 * uartPaceLimit) uartPhase -= uartPaceLimit;
#endif

    if (++watchdog == 4096) {
      LivePlatform::feed();
      watchdog = 0;
    }

    int32_t sumI = 0, sumQ = 0;
    const bool acquired = sawBusy && readIqSums(now, period * 3, sumI, sumQ);
    writeRegister(iqCtrl, estimator);
    if (acquired) {
      // Keep four of the estimator's six fractional bits after averaging the ADC samples.
#if !LIVE_RX_IQ_MODE1
      if constexpr ((iqWindow & (iqWindow - 1)) == 0) {
        i = sumI >> __builtin_ctz(4u * iqWindow);
        q = sumQ >> __builtin_ctz(4u * iqWindow);
      } else {
        i = sumI < 0 ? -1 - (-1 - sumI) / (4 * iqWindow) : sumI / (4 * iqWindow);
        q = sumQ < 0 ? -1 - (-1 - sumQ) / (4 * iqWindow) : sumQ / (4 * iqWindow);
      }
#else
      i = sumI / (4 * iqWindow);
      q = sumQ / (4 * iqWindow);
#endif
      i = i < -15000 ? -15000 : i > 15000 ? 15000 : i;
      q = q < -15000 ? -15000 : q > 15000 ? 15000 : q;
    } else if (sawBusy) {
      ++stats.timeouts;
    } else {
      ++stats.iqUnconfirmed;
    }
    haveSlot = true;
    previous = acquired;
    previousOutput = advanceIqPhase(phase, decimation);
    if (previousOutput) {
      priorIndex = sampleIndex++;
    }
    deadline += period;
    fractional += remainder;
    if (fractional >= cadence) {
      fractional -= cadence;
      ++deadline;
    }
  }

  writeRegister(iqCtrl, (readRegister(iqCtrl) & iqMask & ~1u) | 0x1000u);
  // Terminer seulement la trame déjà engagée. La demande PTT coupe le reste du flux.
  const uint32_t flushStart = cycles();
  const uint32_t flushBudget = clockHz / 250;
  while (send != 0 && cycles() - flushStart < flushBudget) {
    if (uartSend(frames[readFrame][send])) {
      ++send;
      if (send == wireFrameSize) {
        send = 0;
        readFrame = (readFrame + 1) & (frameCount - 1);
        stats.sent += wireSamples;
      }
    }
  }
  stats.samples = sampleIndex;
  const uint32_t rawSlots = (!LIVE_RX_MPX3 && LIVE_RX_WIDE_CAPTURE ? sampleIndex / 2u : sampleIndex) * decimation + phase;
  stats.captured = rawSlots - stats.skipped - stats.timeouts;
  stats.maxLate = maxLate;
  pcmRxCommands.collectTail(clockHz);
#if !LIVE_RX_MPX3
  stats.pcmFrames = stats.sent / pcmRxPairs;
#endif
}
