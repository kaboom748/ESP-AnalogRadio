#pragma once

// The source sends timestamped, phase-aligned averages of two RAW I/Q words.
// Keep the existing 240 → 120 kHz MPX filter and 40 kHz PCMR decoder.

namespace rawRx {

constexpr int16_t sine[256] = {
  0, 402, 804, 1205, 1606, 2006, 2404, 2801, 3196, 3590, 3981, 4370, 4756, 5139, 5520, 5897,
  6270, 6639, 7005, 7366, 7723, 8076, 8423, 8765, 9102, 9434, 9760, 10080, 10394, 10702, 11003, 11297,
  11585, 11866, 12140, 12406, 12665, 12916, 13160, 13395, 13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978,
  15137, 15286, 15426, 15557, 15679, 15791, 15893, 15986, 16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379,
  16384, 16379, 16364, 16340, 16305, 16261, 16207, 16143, 16069, 15986, 15893, 15791, 15679, 15557, 15426, 15286,
  15137, 14978, 14811, 14635, 14449, 14256, 14053, 13842, 13623, 13395, 13160, 12916, 12665, 12406, 12140, 11866,
  11585, 11297, 11003, 10702, 10394, 10080, 9760, 9434, 9102, 8765, 8423, 8076, 7723, 7366, 7005, 6639,
  6270, 5897, 5520, 5139, 4756, 4370, 3981, 3590, 3196, 2801, 2404, 2006, 1606, 1205, 804, 402,
  0, -402, -804, -1205, -1606, -2006, -2404, -2801, -3196, -3590, -3981, -4370, -4756, -5139, -5520, -5897,
  -6270, -6639, -7005, -7366, -7723, -8076, -8423, -8765, -9102, -9434, -9760, -10080, -10394, -10702, -11003, -11297,
  -11585, -11866, -12140, -12406, -12665, -12916, -13160, -13395, -13623, -13842, -14053, -14256, -14449, -14635, -14811, -14978,
  -15137, -15286, -15426, -15557, -15679, -15791, -15893, -15986, -16069, -16143, -16207, -16261, -16305, -16340, -16364, -16379,
  -16384, -16379, -16364, -16340, -16305, -16261, -16207, -16143, -16069, -15986, -15893, -15791, -15679, -15557, -15426, -15286,
  -15137, -14978, -14811, -14635, -14449, -14256, -14053, -13842, -13623, -13395, -13160, -12916, -12665, -12406, -12140, -11866,
  -11585, -11297, -11003, -10702, -10394, -10080, -9760, -9434, -9102, -8765, -8423, -8076, -7723, -7366, -7005, -6639,
  -6270, -5897, -5520, -5139, -4756, -4370, -3981, -3590, -3196, -2801, -2404, -2006, -1606, -1205, -804, -402,
};
constexpr int16_t lowpass[7] = {-49, 117, 203, -869, -521, 4864, 8894};
constexpr uint32_t GridHz = 240000;
constexpr uint32_t MixerHz = 80000;
constexpr uint32_t SourceStep = 1024;
constexpr uint8_t MpxHalfTaps = 31;
constexpr uint8_t MpxTaps = 2u * MpxHalfTaps + 1u;

struct Complex { int16_t i, q; };

inline __attribute__((always_inline)) int32_t sinQ14(uint32_t phase) {
  const uint8_t at = phase >> 24;
  const int32_t current = sine[at];
  const int32_t delta = sine[uint8_t(at + 1)] - current;
  return current + ((int32_t((phase >> 16) & 255u) * delta + 128) >> 8);
}

inline __attribute__((always_inline)) int16_t limit(int32_t value) {
  return value < -15000 ? -15000 : value > 15000 ? 15000 : value;
}

inline __attribute__((always_inline)) int32_t filterMpx(const int32_t* newest) {
  // Half-band for the RAW discriminator at 240 kS/s. Keep RDS at 57 kHz.
  constexpr int16_t oddTaps[] = {
    5206, -1700, 980, -659, 472, -348, 259, -193,
    143, -104, 74, -51, 34, -21, 12, -8,
  };
  const int32_t* center = newest - MpxHalfTaps;
  int32_t sum = 8192 * center[0];
  #pragma GCC unroll 16
  for (unsigned tap = 0; tap < MpxHalfTaps / 2u + 1u; ++tap) {
    const int lag = 2 * int(tap) + 1;
    sum += oddTaps[tap] * (center[-lag] + center[lag]);
  }
  return sum;
}

struct Stream {
  Stats& stats;
  const uint32_t period;
  const uint32_t remainder;
  const uint32_t maxBridge;
  const uint32_t mixerStep;
  const uint32_t uartByteCycles;
  uint32_t gridTick = 0, previousTick = 0, fractional = 0;
  int32_t dcI = 0, dcQ = 0, discriminatorDc = 0, signal = 0;
  Complex previous{}, previousFiltered{};
  Complex fir[26]{};
  uint16_t sendOffset = 0;
  uint32_t nextUart = 0;
  uint8_t firIndex = 0, firValid = 0, mpxIndex = 0, mpxValid = 0, decimation = 0;
  uint8_t readFrame = 0, writeFrame = 0;
  bool haveGrid = false, haveInput = false, haveFiltered = false, haveCarrier = false;
  bool uartPaced = false;

  Stream(Stats& out, uint32_t sourceClock, uint32_t frontClock)
    : stats(out), period(sourceClock / GridHz), remainder(sourceClock % GridHz),
      maxBridge(sourceClock / 80000u),
      mixerStep(uint32_t((uint64_t(MixerHz) << 32) / sourceClock)),
      uartByteCycles(frontClock / 140000u) {}

  inline __attribute__((always_inline)) void advance() {
    gridTick += period;
    fractional += remainder;
    if (fractional >= GridHz) {
      fractional -= GridHz;
      ++gridTick;
    }
  }

  LIVE_IRAM_SECTION("raw_uart") __attribute__((noinline)) void sendAudio(uint8_t budget) {
    if (readFrame == writeFrame) {
      uartPaced = false;
      return;
    }
    const uint32_t now = cycles();
    if (!uartPaced || int32_t(now - nextUart) > int32_t(8u * uartByteCycles)) {
      nextUart = now;
      uartPaced = true;
    }
    // Retain the original 140 kB/s serial pacing for the 133 kB/s PCMR stream.
    while (budget-- && readFrame != writeFrame && int32_t(now - nextUart) >= 0 &&
           uartSend(frames[readFrame][sendOffset])) {
      nextUart += uartByteCycles;
      if (++sendOffset == wireFrameSize) {
        sendOffset = 0;
        readFrame = (readFrame + 1) & (frameCount - 1);
        stats.sent += pcmRxPairs;
      }
    }
  }

  LIVE_IRAM_SECTION("raw_grid") __attribute__((noinline)) void emit(Complex sample, bool valid) {
    if (!valid) {
      firValid = 0;
    } else if (firValid < 13) {
      ++firValid;
    }
    fir[firIndex] = fir[firIndex + 13] = sample;
    if (++firIndex == 13) firIndex = 0;

    bool phaseValid = false;
    int32_t phase = 0;
    if (firValid == 13) {
      const Complex* const history = fir + firIndex;
      int32_t i = int32_t(history[6].i) * lowpass[6];
      int32_t q = int32_t(history[6].q) * lowpass[6];
      for (unsigned tap = 0; tap < 6; ++tap) {
        i += (history[tap].i + history[12 - tap].i) * lowpass[tap];
        q += (history[tap].q + history[12 - tap].q) * lowpass[tap];
      }
      const Complex filtered{limit(i >> 14), limit(q >> 14)};
      if (haveFiltered) {
        // Native RAW A+jB winds in the opposite direction to the PCMR MPX.
        const int32_t measured = -discriminate(filtered.i, filtered.q, previousFiltered.i, previousFiltered.q);
        if (!haveCarrier) {
          discriminatorDc = int16_t(measured) * 4096;
          haveCarrier = true;
        }
        const int32_t centered = int16_t(uint16_t(measured - (discriminatorDc >> 12)));
        discriminatorDc += (centered * 4096 - (discriminatorDc & 4095)) >> 13;
        discriminatorDc = int32_t(uint32_t(discriminatorDc) << 4) >> 4;
        phase = int16_t(uint16_t(measured - (discriminatorDc >> 12)));
        phaseValid = true;
      }
      previousFiltered = filtered;
      haveFiltered = true;
    } else {
      haveFiltered = false;
    }

    if (!phaseValid) mpxValid = 0;
    pushHistory(phase, mpxIndex, mpxValid, MpxTaps);
    if (++decimation == 2) {
      decimation = 0;
      const bool active = phaseValid && mpxValid == MpxTaps;
      const int32_t mpx = active ? 2 * (filterMpx(&filterHistory[mpxIndex + 128]) >> 14) : 0;
      pcmReceiver.append(mpx, active, uint16_t(signal >> 10), readFrame, writeFrame, stats);
      ++stats.samples;
    }
  }

  LIVE_IRAM_SECTION("raw_observed") __attribute__((noinline)) void observe(
      uint32_t tick, int8_t rawI, int8_t rawQ, bool valid) {
    Complex next{};
    if (valid) {
      dcI += (int32_t(rawI) * 256 - dcI) >> 9;
      dcQ += (int32_t(rawQ) * 256 - dcQ) >> 9;
      const int32_t i = int32_t(rawI) * 64 - (dcI >> 2);
      const int32_t q = int32_t(rawQ) * 64 - (dcQ >> 2);
      const uint32_t phase = tick * mixerStep;
      const int32_t sin = sinQ14(phase);
      const int32_t cos = sinQ14(phase + (1u << 30));
      next = {int16_t((i * cos - q * sin) >> 14), int16_t((i * sin + q * cos) >> 14)};
      signal += (i < 0 ? -i : i) + (q < 0 ? -q : q) - (signal >> 4);
      ++stats.captured;
    }

    if (!haveGrid) {
      gridTick = tick;
      haveGrid = true;
      previousTick = tick;
    }
    const uint32_t span = tick - previousTick;
    const bool bridge = valid && haveInput && span <= maxBridge;
    if (span > 120u * period) {
      // A stalled link should not monopolize SPI and the stop-command parser.
      gridTick = tick;
      fractional = 0;
      firValid = mpxValid = 0;
      haveFiltered = false;
      stats.skipped += span / period;
    }
    const uint32_t scale = span == SourceStep ? (1u << 14) : bridge && span ? (1u << 24) / span : 0u;
    while (int32_t(tick - gridTick) >= 0) {
      if (gridTick == tick && valid) {
        emit(next, true);
      } else if (bridge) {
        const int32_t weight = ((gridTick - previousTick) * scale) >> 9;
        emit({int16_t(previous.i + (((next.i - previous.i) * weight) >> 15)),
              int16_t(previous.q + (((next.q - previous.q) * weight) >> 15))}, true);
      } else {
        emit({}, false);
        ++stats.skipped;
      }
      advance();
    }
    previous = next;
    previousTick = tick;
    haveInput = valid;
  }
};

} // namespace rawRx
