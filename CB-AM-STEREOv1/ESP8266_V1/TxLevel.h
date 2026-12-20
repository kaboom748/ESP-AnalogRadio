// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <math.h>
#include <stdint.h>

namespace isb {
// V14 APWR is an attenuation index, with 0 the highest drive. Use the
// same digital transfer on both direct-IQ paths. These are relative
// amplitude targets. The PHY, board and antenna still determine RF power.
constexpr int txFraction = 20;
constexpr int txUnit = 1 << txFraction;
constexpr unsigned txApwrMax = 191;

// Compute once before keying. Keep the original full-scale DSP ceiling,
// and on a biased unipolar DAC limit both axes to the smaller free span.
// Quantize the gain only after applying both factors.
static inline int apwrGain(unsigned apwr, int fullQ16, int span, int reference) {
  if (apwr > txApwrMax || fullQ16 <= 0 || fullQ16 > 2660 ||
      span <= 0 || span > reference) return 0;
  const float drive = powf(10.0f, -float(apwr) / 160.0f); // 1/8 dB per step
  const int base = fullQ16 << (txFraction - 16);
  return int((float(base) * float(span) / float(reference)) * drive + 0.5f);
}

// Each input component fits int16_t. Rotation gives a peak below 46400.
// The three-tap hold correction leaves the quantizer input below 43000.
// Rotating the previous half-code errors contributes less than one code.
static_assert(43000LL * (2660 << (txFraction - 16)) + 2LL * txUnit < INT32_MAX,
              "TX gain exceeds int32_t quantizer headroom");
static_assert((164LL + 195) * (txUnit / 2) < INT32_MAX,
              "TX feedback accumulator overflow");
} // namespace isb
