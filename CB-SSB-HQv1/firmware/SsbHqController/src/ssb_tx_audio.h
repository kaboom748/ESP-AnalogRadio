#pragma once

#include <stdint.h>

// Matched unity-magnitude phase shifters. For positive audio frequencies,
// shiftedQ lags shiftedI by 90 degrees when fed the same input. Each profile's
// coefficients minimize differential phase error over its audio passband.
template <uint32_t Rate>
class SsbQuadrature {
  static_assert(Rate == 36000 || Rate == 48000, "Unsupported SSB audio rate");
  struct AllPass {
    int32_t previousOutput = 0;
    int32_t residue = 0;

    inline __attribute__((always_inline)) int32_t step(int32_t x, int32_t& previousInput, int32_t coefficient) {
      const int32_t prior = previousOutput;
      const int32_t product = (x - prior) * coefficient + residue;
      const int32_t update = (product + 16384) >> 15;
      const int32_t y = previousInput - x + prior + update;
      residue = product - update * 32768;
      previousInput = prior;
      previousOutput = y;
      return y;
    }
  };

  static constexpr int32_t voicePhaseI_[5] = {
      Rate == 36000 ? 29454 : 28160, Rate == 36000 ? 15987 : 13469,
      Rate == 36000 ? 7041 : 5608, Rate == 36000 ? 2748 : 2130, Rate == 36000 ? 836 : 639};
  static constexpr int32_t voicePhaseQ_[5] = {
      Rate == 36000 ? 22601 : 20066, Rate == 36000 ? 10791 : 8791,
      Rate == 36000 ? 4467 : 3501, Rate == 36000 ? 1610 : 1238, Rate == 36000 ? 259 : 197};
  // Fit the same five sections on the wider 90 Hz–12 kHz grid.
  static constexpr int32_t widePhaseI_[5] = {
      Rate == 36000 ? 30615 : 30365, Rate == 36000 ? 18634 : 17574,
      Rate == 36000 ? 8264 : 7326, Rate == 36000 ? 3124 : 2610, Rate == 36000 ? 928 : 740};
  static constexpr int32_t widePhaseQ_[5] = {
      Rate == 36000 ? 25181 : 24441, Rate == 36000 ? 12748 : 11657,
      Rate == 36000 ? 5162 : 4439, Rate == 36000 ? 1806 : 1470, Rate == 36000 ? 285 : 225};
  const int32_t* phaseI_ = voicePhaseI_;
  const int32_t* phaseQ_ = voicePhaseQ_;
  AllPass direct_[2][5]{};
  AllPass delayed_[2][5]{};
  int32_t previousI_[2]{};
  int32_t previousQ_[2]{};
  int32_t delay_ = 0;
  uint8_t slot_ = 0;

public:
  void reset(bool wide = false) {
    *this = {};
    phaseI_ = wide ? widePhaseI_ : voicePhaseI_;
    phaseQ_ = wide ? widePhaseQ_ : voicePhaseQ_;
  }

  // For analytic I/Q at the tuned carrier, USB is (shiftedI - shiftedQ)/2
  // and LSB is (shiftedI + shiftedQ)/2. Inputs have up to 13 significant bits.
  inline __attribute__((always_inline)) void process(int32_t i, int32_t q,
                                                       int32_t& shiftedI, int32_t& shiftedQ) {
    int32_t priorI = previousI_[slot_];
    int32_t priorQ = previousQ_[slot_];
    previousI_[slot_] = i;
    previousQ_[slot_] = q;
    // Each section's delayed input is its predecessor's old output.
    for (unsigned stage = 0; stage < 5; ++stage) {
      i = direct_[slot_][stage].step(i, priorI, phaseI_[stage]);
      q = delayed_[slot_][stage].step(q, priorQ, phaseQ_[stage]);
    }
    shiftedI = i;
    shiftedQ = delay_;
    delay_ = q;
    slot_ ^= 1u;
  }
};

class SsbTxAudio {
  struct Section {
    int32_t y1 = 0, y2 = 0, residue = 0;

    template <bool HighPass>
    inline __attribute__((always_inline)) int32_t step(int32_t x, int32_t& x1, int32_t& x2,
                                                       const int32_t (&c)[3]) {
      const int32_t feed = x + x2 + (HighPass ? -2 * x1 : 2 * x1);
      // Filter products can cancel. Keep their low 32 bits in unsigned
      // arithmetic so the cancellations do not depend on signed overflow.
      const uint32_t products = uint32_t(c[0]) * uint32_t(feed) - uint32_t(c[1]) * uint32_t(y1) -
                                uint32_t(c[2]) * uint32_t(y2) + uint32_t(residue);
      const int32_t accumulator = static_cast<int32_t>(products);
      const int32_t y = (accumulator + 16384) >> 15;
      residue = accumulator - y * 32768;
      x2 = y2;
      x1 = y1;
      y2 = y1;
      y1 = y;
      return y;
    }
  };

  // At 36 kS/s, the two eighth-order 0.15 dB Chebyshev filters place the
  // nominal -6 dB TX voice edges close to 200 and 2800 Hz.
  static constexpr int32_t highPass_[4][3] = {
      {29592, -60052, 27610}, {31990, -63925, 31269},
      {32494, -64958, 32248}, {32689, -65356, 32632},
  };
  static constexpr int32_t lowPass_[4][3] = {
      {197, -56843, 24877}, {625, -56309, 26042},
      {1243, -55996, 28201}, {1729, -56963, 31111},
  };
  // Q15 eighth-order 0.15 dB Chebyshev filters. Their measured edge response
  // is near -6 dB at 100 Hz and 12 kHz at the same 36 kS/s PCM rate.
  static constexpr int32_t wideHighPass_[4][3] = {
      {30864, -62761, 30078}, {32382, -64749, 32009},
      {32634, -65261, 32507}, {32731, -65457, 32700},
  };
  static constexpr int32_t wideLowPass_[4][3] = {
      {4790, -18649, 5374}, {12097, 1451, 14168},
      {18806, 19554, 22900}, {22993, 29582, 29620},
  };

  static constexpr uint16_t logMantissa_[65] = {
      0, 92, 182, 271, 358, 445, 530, 613, 696, 778, 858, 937,
      1016, 1093, 1169, 1244, 1319, 1392, 1465, 1536, 1607, 1677, 1746, 1814,
      1882, 1949, 2015, 2080, 2145, 2208, 2272, 2334, 2396, 2457, 2518, 2578,
      2637, 2696, 2754, 2812, 2869, 2926, 2982, 3037, 3092, 3146, 3200, 3254,
      3307, 3359, 3412, 3463, 3514, 3565, 3615, 3665, 3715, 3764, 3812, 3861,
      3908, 3956, 4003, 4050, 4096,
  };

  // One turn in Q8 polar-link units at 36 kS/s: 65536 * 256 * 36000 / 78125.
  static constexpr int32_t Turn = 7730941;
  // Interpolation on 1/(1+x) and atan(x), x from 0 to 1. Range reduction
  // keeps the phase conversion out of the division and trig libraries.
  static constexpr uint16_t reciprocal_[65] = {
      32768, 32264, 31775, 31301, 30840, 30394, 29959, 29537, 29127, 28728,
      28340, 27962, 27594, 27236, 26887, 26546, 26214, 25891, 25575, 25267,
      24966, 24672, 24385, 24105, 23831, 23564, 23302, 23046, 22795, 22550,
      22310, 22075, 21845, 21620, 21400, 21183, 20972, 20764, 20560, 20361,
      20165, 19973, 19784, 19600, 19418, 19240, 19065, 18893, 18725, 18559,
      18396, 18236, 18079, 17924, 17772, 17623, 17476, 17332, 17190, 17050,
      16913, 16777, 16644, 16513, 16384,
  };
  static constexpr int32_t arctangent_[65] = {
      0, 19224, 38438, 57634, 76801, 95932, 115015, 134044, 153009, 171900,
      190711, 209432, 228055, 246574, 264980, 283266, 301426, 319453, 337340, 355083,
      372675, 390111, 407386, 424497, 441438, 458206, 474797, 491208, 507437, 523481,
      539337, 555004, 570480, 585764, 600855, 615751, 630453, 644960, 659272, 673388,
      687310, 701038, 714573, 727915, 741065, 754025, 766795, 779378, 791775, 803987,
      816017, 827865, 839534, 851026, 862344, 873488, 884461, 895266, 905904, 916378,
      926690, 936843, 946839, 956679, 966368,
  };

  SsbQuadrature<36000> quadrature_;
  Section high_[4];
  Section low_[4];
  int32_t input1_ = 0, input2_ = 0;
  int32_t currentI_ = 0, currentQ_ = 0;
  int32_t previousPhase_ = 0, phaseResidue_ = 0;
  struct ComplexSample { int32_t i, q; };
  ComplexSample previous1_{}, previous2_{}, previous3_{}, previous4_{}, previous5_{};
  int16_t previousStep_ = 0, previousStep2_ = 0;
  // Bit 0 selects the carrier and bit 1 selects the +12 kHz pilot. At
  // 36 kSa/s the edge phasor repeats every three samples. LSB mirrors it.
  static constexpr ComplexSample pilotPhasors_[4][3] = {
      {{0, 0}, {0, 0}, {0, 0}},
      {{287, 0}, {287, 0}, {287, 0}},
      {{152, 0}, {-76, 132}, {-76, -132}},
      {{439, 0}, {211, 132}, {211, -132}},
  };
  static constexpr uint16_t QuietHoldSamples = 180;  // 5 ms at 36 kSa/s.
  static constexpr uint16_t GateOff = 0x8000;  // Polar link silence marker.
  const ComplexSample* pilots_ = pilotPhasors_[3];
  uint16_t quietSamples_ = QuietHoldSamples;
  uint8_t pilotPhase_ = 0;
  bool gateQuiet_ = false;
  bool wide_ = false;

  static inline __attribute__((always_inline)) int32_t phaseOf(int32_t i, int32_t q) {
    if (!q) return i < 0 ? Turn / 2 : 0;
    if (!i) return q < 0 ? -Turn / 4 : Turn / 4;
    const uint32_t x = i < 0 ? -i : i;
    const uint32_t y = q < 0 ? -q : q;
    const bool steep = y > x;
    const uint32_t larger = steep ? y : x;
    const uint32_t smaller = steep ? x : y;
    const unsigned leading = __builtin_clz(larger);
    const uint32_t scaledLarger = (larger << leading) >> 16;
    const uint32_t scaledSmaller = (smaller << leading) >> 16;
    const unsigned reciprocalIndex = (scaledLarger >> 9) & 63u;
    const unsigned fraction = scaledLarger & 511u;
    const unsigned base = reciprocal_[reciprocalIndex];
    const unsigned fall = base - reciprocal_[reciprocalIndex + 1u];
    const unsigned reciprocal = base - ((fall * fraction + 256u) >> 9);
    const unsigned ratio = (scaledSmaller * reciprocal + 16384u) >> 15;
    int32_t phase = arctangent_[64];
    if (ratio < 32768u) {
      const unsigned index = ratio >> 9;
      const int32_t lower = arctangent_[index];
      const int32_t rise = arctangent_[index + 1u] - lower;
      phase = lower + ((rise * int32_t(ratio & 511u) + 256) >> 9);
    }
    if (steep) phase = Turn / 4 - phase;
    if (i < 0) phase = Turn / 2 - phase;
    return q < 0 ? -phase : phase;
  }

  static inline __attribute__((always_inline)) int32_t interpolateMidpoint(int32_t outer, int32_t center) {
    // Cubic half-sample interpolation for the 2.8 kHz voice passband.
    // Return twice the interpolated value to retain the ASK lookup scale.
    return (9 * center - outer + 4) >> 3;
  }

  static inline __attribute__((always_inline)) int32_t interpolateWideMidpoint(
      int32_t outer, int32_t inner, int32_t center) {
    // Six-tap half-sample delay. Over 0–12 kHz its gain ripple is ±0.24 dB.
    return (1519 * outer - 5168 * inner + 20033 * center + 8192) >> 14;
  }

  inline uint16_t amplitude(int32_t i, int32_t q) {
    // Magnitude of the twice-scaled midpoint divided by 8192.
    // Working on squared magnitude gives the RF law of 0.2429 dB per ASK step.
    constexpr uint32_t unityPower = 8192u * 8192u;
    constexpr uint16_t highestAttenuation = 127u * 256u;
    const uint32_t power = uint32_t(i * i) + uint32_t(q * q);
    if (power >= unityPower) return 0;
    // Keep phase through envelope nulls. With no pilots, mute only after
    // sustained PCM silence and once the filter tail reaches the ASK floor.
    if (power < 55202u) {
      return gateQuiet_ && quietSamples_ == QuietHoldSamples ? GateOff : highestAttenuation;
    }
    const unsigned leading = __builtin_clz(power);
    const uint32_t normalized = power << leading;
    const unsigned index = (normalized >> 25) & 63u;
    const unsigned fraction = (normalized >> 17) & 255u;
    const unsigned lower = logMantissa_[index];
    const unsigned upper = logMantissa_[index + 1u];
    const unsigned mantissa = lower + (((upper - lower) * fraction + 128u) >> 8);
    const unsigned logRatio = ((leading - 5u) << 12) - mantissa;
    const unsigned ask = (logRatio * 3173u + 2048u) >> 12;
    return ask > highestAttenuation ? highestAttenuation : ask;
  }

public:
  void reset(unsigned bandwidthHz = 2800, uint8_t pilotMask = 3) {
    *this = {};
    wide_ = bandwidthHz == 12000;
    pilots_ = pilotPhasors_[pilotMask & 3u];
    gateQuiet_ = (pilotMask & 3u) == 0;
    quadrature_.reset(wide_);
  }

  // Time-bound independent stages to leave space for ADC and SPI servicing.
  // Feed exactly one signed PCM12 sample before each endSample().
  void IRAM_ATTR beginSample(int16_t pcm) {
    if (gateQuiet_) {
      if (pcm != 0) quietSamples_ = 0;
      else if (quietSamples_ < QuietHoldSamples) ++quietSamples_;
    }
    // Keep one extra bit of accumulator headroom in the wide SOS cascade.
    int32_t audio = int32_t(pcm) * (wide_ ? 4 : 8);
    int32_t prior1 = input1_;
    int32_t prior2 = input2_;
    input2_ = input1_;
    input1_ = audio;
    // Forward two output histories to the next section before overwriting them.
    const auto& highPass = wide_ ? wideHighPass_ : highPass_;
    const auto& lowPass = wide_ ? wideLowPass_ : lowPass_;
    for (unsigned k = 0; k < 4; ++k) audio = high_[k].step<true>(audio, prior1, prior2, highPass[k]);
    for (unsigned k = 0; k < 4; ++k) audio = low_[k].step<false>(audio, prior1, prior2, lowPass[k]);
    audio = wide_ ? (audio + 1) >> 1 : (audio + 2) >> 2;
    int32_t i, q;
    quadrature_.process(audio, audio, i, q);
    i += pilots_[pilotPhase_].i;
    q += pilots_[pilotPhase_].q;
    if (++pilotPhase_ == 3) pilotPhase_ = 0;
    currentI_ = i;
    currentQ_ = q;
  }

  // The RF WEMO applies the USB/LSB sign to the same 4-byte SPI record.
  uint32_t IRAM_ATTR endSample() {
    const int32_t i = currentI_;
    const int32_t q = currentQ_;
    const int32_t phase = phaseOf(i, q);
    int32_t delta = phase - previousPhase_;
    if (delta > Turn / 2) delta -= Turn;
    else if (delta < -Turn / 2) delta += Turn;
    const int32_t preciseStep = delta + phaseResidue_;
    const int32_t step = (preciseStep + 128) >> 8;
    phaseResidue_ = preciseStep - step * 256;
    previousPhase_ = phase;

    int32_t centerI, centerQ;
    int16_t centeredStep;
    if (wide_) {
      // The six-tap midpoint is between n-3 and n-2, two steps earlier.
      centerI = interpolateWideMidpoint(previous5_.i + i, previous4_.i + previous1_.i,
                                        previous3_.i + previous2_.i);
      centerQ = interpolateWideMidpoint(previous5_.q + q, previous4_.q + previous1_.q,
                                        previous3_.q + previous2_.q);
      centeredStep = previousStep2_;
      previousStep2_ = previousStep_;
      previous5_ = previous4_;
      previous4_ = previous3_;
    } else {
      // The four-tap midpoint is between n-2 and n-1, one step earlier.
      centerI = interpolateMidpoint(previous3_.i + i, previous2_.i + previous1_.i);
      centerQ = interpolateMidpoint(previous3_.q + q, previous2_.q + previous1_.q);
      centeredStep = previousStep_;
    }
    previousStep_ = int16_t(step);
    previous3_ = previous2_;
    previous2_ = previous1_;
    previous1_ = {i, q};
    return uint32_t(uint16_t(centeredStep)) << 16 | amplitude(centerI, centerQ);
  }

  uint32_t sample(int16_t pcm) {
    beginSample(pcm);
    return endSample();
  }
};
