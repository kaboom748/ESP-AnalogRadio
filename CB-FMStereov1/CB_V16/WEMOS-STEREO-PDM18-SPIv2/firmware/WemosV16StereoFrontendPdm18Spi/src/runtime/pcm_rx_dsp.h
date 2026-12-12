/* SPDX-License-Identifier: GPL-3.0-or-later
 * Stereo and RDS receiver adapted from ESP32C6v3/src/c6_rx_pcm.c.
 */
#pragma once

#include <stdint.h>

namespace pcm_rx_dsp {

#if LIVE_RX_IRAM_HOT
#define LIVE_RX_DSP_SECTION(name) LIVE_IRAM_SECTION("rx_dsp_" name)
// Inline these templates into named non-template IRAM entry points.
#define LIVE_RX_DSP_SAMPLE inline __attribute__((always_inline))
#define LIVE_RX_DSP_INLINE __attribute__((always_inline))
#else
#define LIVE_RX_DSP_SECTION(name)
#define LIVE_RX_DSP_SAMPLE __attribute__((noinline))
#define LIVE_RX_DSP_INLINE
#endif

constexpr unsigned PhaseTaps = 13;
constexpr unsigned OscillatorPeriod = 120;

struct Phasor {
  int16_t sine, cosine;
};

struct RdsCic {
  uint32_t integrator[3], delay[3];
};

struct State {
  int32_t pilot_i, pilot_q, pilot_i2, pilot_q2;
  int32_t sum, difference;
  int32_t filtered_left_q8, filtered_right_q8;
  int16_t mono_history[3][2 * PhaseTaps], stereo_history[3][2 * PhaseTaps];
  RdsCic rds_i, rds_q;
  const int16_t (*taps)[PhaseTaps];
  Phasor correction;
#if LIVE_RX_PREDEC_RDS
  Phasor rdsCorrection;
#endif
  int16_t requested_blend;
  uint16_t blend, blend_target, missed_pilot_updates;
  uint16_t deemphasis_alpha_q12, prepared_quality, difference_gain_q10;
  uint8_t oscillator, phase, history, pilot_ticks, pilot_confidence, pilot_rotation, rds_ticks;
  bool force_mono, locked, have_pilot_phase;
};

struct Output {
  int16_t left, right;
  int8_t rds_i, rds_q;
  bool rds_ready, pilot_locked;
  uint16_t quality;
};

// HQ/MONO suppress the 19 kHz pilot. ROBUST uses the C6's narrower response.
static constexpr int16_t HqTaps[3][PhaseTaps] = {
  {-38, 135, -321, 629, -1156, 2698, 3930, -467, -13, 135, -131, 82, -34},
  {-68, 194, -388, 624, -855, 1026, 4373, 1026, -855, 624, -388, 194, -68},
  {-34, 82, -131, 135, -13, -467, 3930, 2698, -1156, 629, -321, 135, -38},
};
static constexpr int16_t RobustTaps[3][PhaseTaps] = {
  {-46, 42, 178, -406, -99, 2460, 3141, 616, -563, 60, 126, -50, -10},
  {-28, -22, 188, -158, -491, 1539, 3392, 1539, -491, -158, 188, -22, -28},
  {-10, -50, 126, 60, -563, 616, 3141, 2460, -99, -406, 178, 42, -46},
};

static constexpr int16_t Sine[OscillatorPeriod] = {
     0,   214,   428,   641,   852,  1060,  1266,  1468,  1666,  1860,  2048,  2231,
  2408,  2578,  2741,  2896,  3044,  3183,  3314,  3435,  3547,  3650,  3742,  3824,
  3896,  3956,  4006,  4046,  4074,  4090,  4096,  4090,  4074,  4046,  4006,  3956,
  3896,  3824,  3742,  3650,  3547,  3435,  3314,  3183,  3044,  2896,  2741,  2578,
  2408,  2231,  2048,  1860,  1666,  1468,  1266,  1060,   852,   641,   428,   214,
     0,  -214,  -428,  -641,  -852, -1060, -1266, -1468, -1666, -1860, -2048, -2231,
 -2408, -2578, -2741, -2896, -3044, -3183, -3314, -3435, -3547, -3650, -3742, -3824,
 -3896, -3956, -4006, -4046, -4074, -4090, -4096, -4090, -4074, -4046, -4006, -3956,
 -3896, -3824, -3742, -3650, -3547, -3435, -3314, -3183, -3044, -2896, -2741, -2578,
 -2408, -2231, -2048, -1860, -1666, -1468, -1266, -1060,  -852,  -641,  -428,  -214,
};

static constexpr Phasor phasor(unsigned index) {
  return {Sine[index % OscillatorPeriod], Sine[(index + 30u) % OscillatorPeriod]};
}

struct Carriers {
  Phasor pilot, stereo, rds;
};

struct CarrierTable {
  Carriers row[OscillatorPeriod]{};
  constexpr CarrierTable() {
    for (unsigned i = 0; i != OscillatorPeriod; ++i) {
      row[i] = {phasor(i * 19u), phasor(i * 38u), phasor(i * 57u)};
    }
  }
};

static constexpr CarrierTable Oscillators;

// First-octant boundaries for rounding pilot phase to the nearest 1.5 degrees.
static constexpr Phasor PilotBoundaries[30] = {
  {54, 4096}, {161, 4093}, {268, 4087}, {375, 4079}, {481, 4068},
  {588, 4054}, {694, 4037}, {799, 4017}, {904, 3995}, {1008, 3970},
  {1112, 3942}, {1215, 3912}, {1317, 3879}, {1418, 3843}, {1518, 3804},
  {1617, 3763}, {1715, 3720}, {1812, 3674}, {1907, 3625}, {2001, 3574},
  {2094, 3520}, {2186, 3464}, {2276, 3406}, {2364, 3345}, {2451, 3282},
  {2536, 3217}, {2619, 3149}, {2701, 3080}, {2780, 3008}, {2858, 2934},
};

static inline __attribute__((always_inline)) int32_t mul16(int32_t lhs, int32_t rhs) {
#if defined(__XTENSA__)
  int32_t product;
  asm("mul16s %0, %1, %2" : "=a"(product) : "a"(lhs), "a"(rhs));
  return product;
#else
  return lhs * rhs;
#endif
}

static inline __attribute__((always_inline)) int32_t clip(int32_t n, int32_t low, int32_t high) {
  return n < low ? low : n > high ? high : n;
}

static inline LIVE_RX_DSP_INLINE void updateBlendTarget(State& state) {
  if (state.force_mono) state.blend_target = 0;
  else if (state.requested_blend >= 0) state.blend_target = uint16_t(state.requested_blend);
  else state.blend_target = state.locked ? 256u : 0u;
}

static inline void reset(State& state, bool forceMono = false, bool robust = false,
                         unsigned deemphasisUs = 0) {
  state = {};
  state.force_mono = forceMono;
  state.taps = robust ? RobustTaps : HqTaps;
  state.requested_blend = -1;
  state.difference_gain_q10 = 1024;
  state.correction.cosine = 4096;
  // Q12 one-pole coefficients at 40 kS/s. PCMR hosts usually supply this filter.
  state.deemphasis_alpha_q12 = deemphasisUs == 50 ? 1612 : deemphasisUs == 75 ? 1161 : 0;
}

static inline void setBlend(State& state, int percent) {
  if (percent == -1) state.requested_blend = -1;
  else if (unsigned(percent) <= 100u) state.requested_blend = int16_t((unsigned(percent) * 256u + 50u) / 100u);
  else return;
  updateBlendTarget(state);
}

static inline __attribute__((always_inline)) unsigned magnitude(int32_t n) {
  return unsigned(n < 0 ? -n : n);
}

// Inputs are Q14 pilot correlators. Compare slopes directly, with no division.
static inline LIVE_RX_DSP_INLINE unsigned doublePilotRotation(int32_t i, int32_t q) {
  const unsigned ax = magnitude(i), ay = magnitude(q);
  const unsigned large = ax >= ay ? ax : ay;
  const unsigned small = ax >= ay ? ay : ax;
  unsigned begin = 0, end = 30;
  while (begin < end) {
    const unsigned middle = (begin + end) >> 1;
    const Phasor edge = PilotBoundaries[middle];
    if (mul16(small, edge.cosine) >= mul16(large, edge.sine)) begin = middle + 1;
    else end = middle;
  }
  unsigned rotation = ax >= ay ? begin : 60u - begin;
  if ((i < 0) != (q < 0)) rotation = OscillatorPeriod - rotation;
  return rotation == OscillatorPeriod ? 0 : rotation;
}

static LIVE_RX_DSP_SECTION("pilot") __attribute__((noinline)) void updatePilot(State& state, bool signalPresent) {
  const int32_t i = state.pilot_i2 >> 12;
  const int32_t q = state.pilot_q2 >> 12;
  const bool present = signalPresent && magnitude(i) + magnitude(q) >= 32u;
  bool coherent = false;
  if (present) {
    // Extrapolate the two equal low-pass stages to reduce phase lag
    // from a small pilot frequency offset without opening the loop bandwidth.
    const int32_t phaseI = (2 * state.pilot_i - state.pilot_i2) >> 12;
    const int32_t phaseQ = (2 * state.pilot_q - state.pilot_q2) >> 12;
    const unsigned rotation = doublePilotRotation(phaseI, phaseQ);
    const unsigned drift = magnitude(int32_t(rotation) - state.pilot_rotation);
    coherent = !state.have_pilot_phase || drift <= 8u || drift >= 112u;
    if (coherent) {
      const unsigned cosine = rotation < 90u ? rotation + 30u : rotation - 90u;
      state.correction = {Sine[rotation], Sine[cosine]};
#if LIVE_RX_PREDEC_RDS
      // The stereo correction is twice the pilot phase. The sign of
      // the pilot quadrature selects the half turn for its third harmonic.
      const unsigned pilotPhase = rotation + (phaseQ < 0 ? OscillatorPeriod : 0);
      state.rdsCorrection = phasor((3 * pilotPhase + 1) / 2);
#endif
    }
    state.pilot_rotation = uint8_t(rotation);
  }
  state.have_pilot_phase = present;
  if (coherent) {
    state.missed_pilot_updates = 0;
    if (state.pilot_confidence < 48u) ++state.pilot_confidence;
    if (state.pilot_confidence == 48u) state.locked = true;
  } else if (state.locked) {
    if (++state.missed_pilot_updates == 375u) {
      state.locked = false;
      state.pilot_confidence = 0;
    }
  } else {
    state.pilot_confidence = state.pilot_confidence < 4u ? 0 : state.pilot_confidence - 4u;
  }
  updateBlendTarget(state);
}

static inline __attribute__((always_inline)) void rdsInput(RdsCic& cic, int32_t sample) {
  cic.integrator[0] += uint32_t(sample);
  cic.integrator[1] += cic.integrator[0];
  cic.integrator[2] += cic.integrator[1];
}

static inline int32_t rdsComb(RdsCic& cic) {
  // Unsigned integrators and combs can wrap. The final difference fits int32_t.
  uint32_t value = cic.integrator[2];
  for (unsigned stage = 0; stage < 3; ++stage) {
    const uint32_t previous = value;
    value -= cic.delay[stage];
    cic.delay[stage] = previous;
  }
  return int32_t(value);
}

static inline int8_t rdsOutput(RdsCic& cic) {
  return int8_t(clip(rdsComb(cic) >> 16, -127, 127));
}

#if LIVE_RX_PREDEC_RDS
struct RdsCarrierAt240k {
  Phasor row[80]{};

  constexpr RdsCarrierAt240k() {
    for (unsigned sample = 0; sample < 80; ++sample) {
      const unsigned twiceIndex = 57 * sample;
      const Phasor first = phasor(twiceIndex / 2);
      const Phasor second = phasor((twiceIndex + 1) / 2);
      row[sample] = {int16_t((first.sine + second.sine) / 2),
                     int16_t((first.cosine + second.cosine) / 2)};
    }
  }
};

static constexpr RdsCarrierAt240k Rds240k;

struct PredecimatedRds {
  RdsCic i, q;
  uint8_t phase, count;
  bool ready;

  LIVE_RX_DSP_SECTION("rds_push") __attribute__((noinline)) void push(int32_t sample) {
    const Phasor& carrier = Rds240k.row[phase];
    if (++phase == 80) phase = 0;
    // Bound the full-scale 48:1 CIC result to the signed comb range.
    const int32_t limited = clip(sample, -16384, 16383);
    rdsInput(i, mul16(limited, carrier.cosine) >> 12);
    rdsInput(q, mul16(limited, carrier.sine) >> 12);
    if (++count == 48) {
      count = 0;
      ready = true;
    }
  }

  LIVE_RX_DSP_INLINE void take(Output& output, const State& state) {
    output.rds_ready = ready;
    if (!ready) return;
    ready = false;
    const int32_t baseI = rdsComb(i) >> 16;
    const int32_t baseQ = rdsComb(q) >> 16;
    const Phasor fix = state.locked ? state.rdsCorrection : Phasor{0, 4096};
    const int32_t fixedI = mul16(baseI, fix.cosine) - mul16(baseQ, fix.sine);
    const int32_t fixedQ = mul16(baseQ, fix.cosine) + mul16(baseI, fix.sine);
    output.rds_i = int8_t(clip((fixedI + 65536) >> 17, -127, 127));
    output.rds_q = int8_t(clip((fixedQ + 65536) >> 17, -127, 127));
  }
};
#endif

struct Filtered {
  int32_t mono, stereo;
};

template<bool Stereo>
static inline __attribute__((always_inline)) Filtered firPhaseKernel(const int16_t* coefficients,
                                                                    const int16_t* sum, const int16_t* difference) {
  Filtered filtered{};
#pragma GCC unroll 13
  for (unsigned tap = 0; tap < PhaseTaps; ++tap) {
    const int32_t coefficient = coefficients[tap];
    filtered.mono += mul16(coefficient, sum[-int(tap)]);
    if constexpr (Stereo) filtered.stereo += mul16(coefficient, difference[-int(tap)]);
  }
  return filtered;
}

template<bool Stereo>
static __attribute__((noinline)) Filtered firPhase(const int16_t* coefficients,
                                                  const int16_t* sum, const int16_t* difference) {
  return firPhaseKernel<Stereo>(coefficients, sum, difference);
}

#if LIVE_RX_IRAM_HOT
template<>
LIVE_RX_DSP_SECTION("fir_mono") __attribute__((noinline)) Filtered firPhase<false>(
    const int16_t* coefficients, const int16_t* sum, const int16_t* difference) {
  return firPhaseKernel<false>(coefficients, sum, difference);
}

template<>
LIVE_RX_DSP_SECTION("fir_stereo") __attribute__((noinline)) Filtered firPhase<true>(
    const int16_t* coefficients, const int16_t* sum, const int16_t* difference) {
  return firPhaseKernel<true>(coefficients, sum, difference);
}
#endif

static inline int16_t deemphasize(int32_t input, int32_t& previousQ8, int32_t alphaQ12) {
  previousQ8 += ((input * 256 - previousQ8) * alphaQ12 + 2048) >> 12;
  return int16_t((previousQ8 + 128) >> 8);
}

// 120 kS/s, one turn = 65536 phase units. A 240 kS/s IQ discriminator must
// double its downsampled result before passing it here. Finish this input on
// the next IQ slot before preparing another MPX sample.
template<bool UseMpxRds = true>
static LIVE_RX_DSP_SAMPLE void prepareSample(State& state, int32_t mpxPhaseQ16, bool valid,
                                            uint16_t quality, uint16_t lockFloor = 0) {
  // Match the C6's Q14 / 75 kHz MPX gain without division in the hot loop.
  const int32_t phaseInput = valid ? clip(mpxPhaseQ16, -40958, 40958) : 0;
  const int32_t mpx = (phaseInput * 13107 + 16384) >> 15;
  const Carriers& tone = Oscillators.row[state.oscillator];
  if (++state.oscillator == OscillatorPeriod) state.oscillator = 0;
  state.pilot_i += (mul16(mpx, tone.pilot.sine) - state.pilot_i) >> 10;
  state.pilot_q += (mul16(mpx, tone.pilot.cosine) - state.pilot_q) >> 10;
  state.pilot_i2 += (state.pilot_i - state.pilot_i2) >> 10;
  state.pilot_q2 += (state.pilot_q - state.pilot_q2) >> 10;
  if constexpr (UseMpxRds) {
    rdsInput(state.rds_i, mul16(mpx, tone.rds.cosine) >> 12);
    rdsInput(state.rds_q, mul16(mpx, tone.rds.sine) >> 12);
    ++state.rds_ticks;
  }

  const unsigned phase = state.phase;
  const unsigned history = state.history;
  int16_t* const mono = state.mono_history[phase] + history;
  mono[PhaseTaps] = mono[0] = int16_t(mpx);
  if (!state.force_mono) {
    const Phasor correction = state.correction;
    const int32_t carrier = (mul16(tone.stereo.sine, correction.cosine) +
                             mul16(tone.stereo.cosine, correction.sine)) >> 12;
    const int32_t difference = clip(mul16(mpx, carrier) >> 11, -32768, 32767);
    int16_t* const stereo = state.stereo_history[phase] + history;
    stereo[PhaseTaps] = stereo[0] = int16_t(difference);
  }
  state.prepared_quality = quality;
  if (++state.pilot_ticks == 128u) {
    state.pilot_ticks = 0;
    updatePilot(state, valid && quality >= lockFloor);
  }
}

// A completed output is one signed 12-bit stereo pair at 40 kS/s.
template<bool UseMpxRds = true>
static LIVE_RX_DSP_SAMPLE bool finishSample(State& state, Output& output) {
  const unsigned phase = state.phase;
  const unsigned newest = state.history + PhaseTaps;
  const int16_t* const mono = state.mono_history[phase] + newest;
  const int16_t* const coefficients = state.taps[phase];
  if (state.force_mono) {
    state.sum += firPhase<false>(coefficients, mono, nullptr).mono;
  } else {
    const Filtered result = firPhase<true>(coefficients, mono, state.stereo_history[phase] + newest);
    state.sum += result.mono;
    state.difference += result.stereo;
  }
  if (++state.phase != 3u) return false;
  state.phase = 0;
  if (++state.history == PhaseTaps) state.history = 0;

  const uint16_t target = state.blend_target;
  if (state.blend < target) ++state.blend;
  else if (state.blend > target) --state.blend;
  int32_t audioMono = state.sum >> 10;
  int32_t audioStereo = ((state.difference >> 10) * state.blend) >> 8;
  if (state.difference_gain_q10 != 1024u) {
    audioStereo = (audioStereo * state.difference_gain_q10 + 512) >> 10;
    // Keep the corrected stereo matrix at full level until either channel
    // would clip. Then scale both components together to keep their balance.
    constexpr uint32_t headroom = 2047u << 7;
    const uint32_t peak = (audioMono < 0 ? -audioMono : audioMono) +
                          (audioStereo < 0 ? -audioStereo : audioStereo);
    if (peak > headroom) {
      const int32_t gain = (headroom << 12) / peak;
      audioMono = (audioMono * gain) >> 12;
      audioStereo = (audioStereo * gain) >> 12;
    }
  }
  const int32_t left = clip((audioMono + audioStereo + 64) >> 7, -2048, 2047);
  const int32_t right = clip((audioMono - audioStereo + 64) >> 7, -2048, 2047);
  state.sum = state.difference = 0;
  const uint16_t alpha = state.deemphasis_alpha_q12;
  output.left = alpha ? deemphasize(left, state.filtered_left_q8, alpha) : int16_t(left);
  output.right = alpha ? deemphasize(right, state.filtered_right_q8, alpha) : int16_t(right);
  output.quality = state.prepared_quality & 0x7fffu;
  output.pilot_locked = state.locked && !state.force_mono;
  if constexpr (UseMpxRds) {
    output.rds_ready = state.rds_ticks == 24u;
    if (output.rds_ready) {
      output.rds_i = rdsOutput(state.rds_i);
      output.rds_q = rdsOutput(state.rds_q);
      state.rds_ticks = 0;
    }
  } else {
    output.rds_ready = false;
  }
  return true;
}

// Synchronous entry point for callers with enough time in a single IQ slot.
template<bool UseMpxRds = true>
static inline bool sample(State& state, int32_t mpxPhaseQ16, bool valid, uint16_t quality,
                          Output& output, uint16_t lockFloor = 0) {
  prepareSample<UseMpxRds>(state, mpxPhaseQ16, valid, quality, lockFloor);
  return finishSample<UseMpxRds>(state, output);
}

}  // namespace pcm_rx_dsp

#undef LIVE_RX_DSP_INLINE
#undef LIVE_RX_DSP_SAMPLE
#undef LIVE_RX_DSP_SECTION
