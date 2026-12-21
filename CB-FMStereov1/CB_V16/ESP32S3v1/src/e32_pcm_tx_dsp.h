/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include "e32_tx.h"
#include "esp_attr.h"
#include "sdkconfig.h"

#if !CONFIG_IDF_TARGET_ESP32S3
#error "The stereo PIE kernel requires an ESP32-S3"
#endif

#ifndef E32_V4_TX_COMPENSATION
#define E32_V4_TX_COMPENSATION 0
#endif
#if E32_V4_TX_COMPENSATION != 0 && E32_V4_TX_COMPENSATION != 1
#error "E32_V4_TX_COMPENSATION must be 0 or 1"
#endif
#if E32_V4_TX_COMPENSATION
#include <string.h>
#include "e32_pdm20.h"
#if E32_PDM_CELLS != 24u
#error "S3 TX compensation was measured at PDM24"
#endif
#if !defined(E32_V4_TX_COMP_FREQUENCY_HZ) || !defined(E32_V4_TX_COMP_I_Q14) || !defined(E32_V4_TX_COMP_Q_Q14)
#error "Set the S3 TX calibration frequency and both Q14 carrier coefficients"
#endif
#endif

namespace e32_pcm_tx_dsp {

constexpr unsigned RdsSideSamples = 30;

// 36 -> 120 kHz Q14 interpolator. The 17.7 kHz sinc uses a Kaiser window
// (beta 4.6) and eight input samples of delay. Mirror the fractional phases
// and normalize each coefficient row to 16384 for unity gain at DC.
static constexpr int16_t Fir[10][16] = {
    {0, 37, -71, 113, -158, 202, -240, 264, 16090, 264, -240, 202, -158, 113, -71, 37},
    {-26, 72, -144, 249, -398, 614, -983, 1996, 15854, -1158, 437, -186, 72, -19, -1, 5},
    {-39, 104, -212, 377, -624, 1010, -1728, 3971, 15098, -2226, 996, -518, 272, -135, 60, -22},
    {-49, 131, -267, 481, -811, 1348, -2402, 6096, 13877, -2920, 1402, -769, 426, -224, 107, -42},
    {-57, 147, -301, 547, -936, 1587, -2928, 8265, 12270, -3245, 1634, -924, 525, -283, 137, -54},
    {-59, 150, -308, 564, -978, 1692, -3231, 10362, 10362, -3231, 1692, -978, 564, -308, 150, -59},
    {-54, 137, -283, 525, -924, 1634, -3245, 12270, 8265, -2928, 1587, -936, 547, -301, 147, -57},
    {-42, 107, -224, 426, -769, 1402, -2920, 13877, 6096, -2402, 1348, -811, 481, -267, 131, -49},
    {-22, 60, -135, 272, -518, 996, -2226, 15098, 3971, -1728, 1010, -624, 377, -212, 104, -39},
    {5, -1, -19, 72, -186, 437, -1158, 15854, 1996, -983, 614, -398, 249, -144, 72, -26},
};

// The pilot and the two subcarriers share a phase origin and sample clock.
static const DRAM_ATTR int16_t Pilot[120] = {
    0, 2472, 2693, 461, -2191, -2847, -911, 1855, 2932, 1338, -1474, -2944,
    -1733, 1056, 2883, 2084, -613, -2752, -2385, 154, 2553, 2626, 308, -2291,
    -2803, -763, 1972, 2911, 1199, -1605, -2948, -1605, 1199, 2911, 1972, -763,
    -2803, -2291, 308, 2626, 2553, 154, -2385, -2752, -613, 2084, 2883, 1056,
    -1733, -2944, -1474, 1338, 2932, 1855, -911, -2847, -2191, 461, 2693, 2472,
    0, -2472, -2693, -461, 2191, 2847, 911, -1855, -2932, -1338, 1474, 2944,
    1733, -1056, -2883, -2084, 613, 2752, 2385, -154, -2553, -2626, -308, 2291,
    2803, 763, -1972, -2911, -1199, 1605, 2948, 1605, -1199, -2911, -1972, 763,
    2803, 2291, -308, -2626, -2553, -154, 2385, 2752, 613, -2084, -2883, -1056,
    1733, 2944, 1474, -1338, -2932, -1855, 911, 2847, 2191, -461, -2693, -2472
};
#if E32_V4_TX_COMPENSATION
static constexpr int16_t StockDifference[120] = {
#else
static const DRAM_ATTR int16_t Difference[120] = {
#endif
    0, 17138, -13941, -5797, 18657, -9380, -11027, 18350, -3900, -15177, 16246, 1961,
    -17842, 12553, 7630, -18760, 7630, 12553, -17842, 1961, 16246, -15177, -3900, 18350,
    -11027, -9380, 18657, -5797, -13941, 17138, 0, -17138, 13941, 5797, -18657, 9380,
    11027, -18350, 3900, 15177, -16246, -1961, 17842, -12553, -7630, 18760, -7630, -12553,
    17842, -1961, -16246, 15177, 3900, -18350, 11027, 9380, -18657, 5797, 13941, -17138,
    0, 17138, -13941, -5797, 18657, -9380, -11027, 18350, -3900, -15177, 16246, 1961,
    -17842, 12553, 7630, -18760, 7630, 12553, -17842, 1961, 16246, -15177, -3900, 18350,
    -11027, -9380, 18657, -5797, -13941, 17138, 0, -17138, 13941, 5797, -18657, 9380,
    11027, -18350, 3900, 15177, -16246, -1961, 17842, -12553, -7630, 18760, -7630, -12553,
    17842, -1961, -16246, 15177, 3900, -18350, 11027, 9380, -18657, 5797, 13941, -17138
};
#if E32_V4_TX_COMPENSATION
static_assert(E32_V4_TX_COMP_FREQUENCY_HZ >= UINT32_C(2401000000) &&
              E32_V4_TX_COMP_FREQUENCY_HZ <= UINT32_C(2482500000), "Unsupported TX calibration frequency");
static_assert(E32_V4_TX_COMP_I_Q14 >= 12288 && E32_V4_TX_COMP_I_Q14 <= 18432 &&
              E32_V4_TX_COMP_Q_Q14 >= -4096 && E32_V4_TX_COMP_Q_Q14 <= 4096,
              "TX carrier correction requires in-phase gain 0.75..1.125 and quadrature within +/-0.25");
static_assert(INT64_C(1) * E32_V4_TX_COMP_I_Q14 * E32_V4_TX_COMP_I_Q14 +
              INT64_C(1) * E32_V4_TX_COMP_Q_Q14 * E32_V4_TX_COMP_Q_Q14 <= INT64_C(18432) * 18432,
              "TX stereo-carrier gain exceeds 1.125");

struct DifferenceTable { int16_t samples[120]; };
static constexpr DifferenceTable compensatedDifference() {
    DifferenceTable table{};
    constexpr int32_t scale = 16384;
    for (unsigned phase = 0; phase < 120; ++phase) {
        const int32_t inPhase = StockDifference[phase];
        // Advancing 45 MPX samples rotates the 38 kHz carrier by +90 degrees.
        const int32_t quadrature = StockDifference[(phase + 45) % 120];
        const int32_t value = E32_V4_TX_COMP_I_Q14 * inPhase + E32_V4_TX_COMP_Q_Q14 * quadrature;
        table.samples[phase] = int16_t((value + (value < 0 ? -scale / 2 : scale / 2)) / scale);
    }
    return table;
}

static constexpr DifferenceTable CompensatedDifference = compensatedDifference();
alignas(4) static DRAM_ATTR int16_t Difference[120];

// Select the table before PCM prefill and before the core 0 producer starts.
// The mixer always reads the same DRAM array with its existing phase index.
static inline void prepareCarrier(uint32_t frequency) {
    const int16_t* selected = frequency == E32_V4_TX_COMP_FREQUENCY_HZ
        ? CompensatedDifference.samples : StockDifference;
    memcpy(Difference, selected, sizeof(Difference));
}
#endif
static const DRAM_ATTR int16_t RdsCarrier[120] = {
    330, -326, 314, -294, 267, -233, 194, -150, 102, -52, 0, 52,
    -102, 150, -194, 233, -267, 294, -314, 326, -330, 326, -314, 294,
    -267, 233, -194, 150, -102, 52, 0, -52, 102, -150, 194, -233,
    267, -294, 314, -326, 330, -326, 314, -294, 267, -233, 194, -150,
    102, -52, 0, 52, -102, 150, -194, 233, -267, 294, -314, 326,
    -330, 326, -314, 294, -267, 233, -194, 150, -102, 52, 0, -52,
    102, -150, 194, -233, 267, -294, 314, -326, 330, -326, 314, -294,
    267, -233, 194, -150, 102, -52, 0, 52, -102, 150, -194, 233,
    -267, 294, -314, 326, -330, 326, -314, 294, -267, 233, -194, 150,
    -102, 52, 0, -52, 102, -150, 194, -233, 267, -294, 314, -326
};

// Each vector covers eight signed samples. Rotate the coefficients at build
// time so both input vectors are always aligned, even at ring wrap. The
// newest input is lane (cursor & 7) of the first vector, with tap zero.
struct alignas(16) FirBank { int16_t row[10][8][16]; };
static constexpr FirBank makeFirBank() {
    FirBank bank{};
    for (unsigned phase = 0; phase < 10; ++phase)
        for (unsigned lane = 0; lane < 8; ++lane)
            for (unsigned i = 0; i < 16; ++i)
                bank.row[phase][lane][i] = Fir[phase][(lane + 16 - i) & 15];
    return bank;
}
static const DRAM_ATTR FirBank firBank = makeFirBank();
struct alignas(16) History {
    int16_t left[32], right[32];
    inline __attribute__((always_inline)) void put(unsigned at, int16_t l, int16_t r) {
        left[at] = left[at + 16] = l;
        right[at] = right[at + 16] = r;
    }
};
static DRAM_ATTR History history;
static uint8_t historyAt, interpolationPhase, mpxPhase, rdsPhase, rdsOffset;
static int16_t rdsCurrent, rdsStep, rdsInterpolated;

static inline void reset() {
    history = {};
    historyAt = mpxPhase = rdsPhase = rdsOffset = 0;
    interpolationPhase = 10;
    rdsCurrent = rdsStep = rdsInterpolated = 0;
}

static inline __attribute__((always_inline)) bool pairPending() { return interpolationPhase < 10; }

static inline __attribute__((always_inline)) int16_t extend12(uint16_t value) {
    return int16_t(int32_t(value ^ 0x800u) - 0x800);
}

// loadPair follows completion of the preceding pair (or reset). Its first
// call makes four samples available. The following two calls make three each.
static inline __attribute__((always_inline)) void loadPair(const uint8_t* stereo) {
    historyAt = (historyAt + 1) & 15;
    history.put(historyAt,
        extend12(uint16_t(stereo[0]) | (uint16_t(stereo[1] & 15) << 8)),
        extend12((uint16_t(stereo[2]) << 4) | (stereo[1] >> 4)));
    interpolationPhase -= 10;
}

static inline __attribute__((always_inline)) int16_t mix(int32_t leftQ4, int32_t rightQ4, const uint8_t* envelope) {
    const int32_t difference = (((leftQ4 - rightQ4) >> 1) * Difference[mpxPhase] + 4096) >> 13;
    const int32_t programme = (leftQ4 + rightQ4 + difference) >> 1;
    if (rdsPhase == 0) {
        const int16_t previous = rdsCurrent;
        rdsCurrent = int8_t(envelope[rdsOffset]);
        rdsStep = rdsCurrent - previous;
        rdsInterpolated = previous * 12;
        if (++rdsOffset == RdsSideSamples) rdsOffset = 0;
    }
    const int32_t rds = (rdsInterpolated * RdsCarrier[mpxPhase] + 128) >> 8;
    rdsInterpolated += rdsStep;
    if (++rdsPhase == 12) rdsPhase = 0;
    // Preserve the four fractional bits through the handoff to the RF core.
    const int32_t mpx = programme + Pilot[mpxPhase] + rds;
    if (++mpxPhase == 120) mpxPhase = 0;
    if (mpx > E32_TX_MPX_Q4_FULL_SCALE) return E32_TX_MPX_Q4_FULL_SCALE;
    if (mpx < -E32_TX_MPX_Q4_FULL_SCALE) return -E32_TX_MPX_Q4_FULL_SCALE;
    return int16_t(mpx);
}

// Four PIE dot products, each reducing eight signed 16x16 products into
// the 40-bit ACCX. Even the loose bound 16 * 2048 * 16090 fits int32_t.
// Read the low word intact so the existing Q4 rounding still happens once.
// All six vectors and ACCX are private to this block, with no C calls.
static inline __attribute__((always_inline)) void filterStereo(
    const History& samples, unsigned at, unsigned phase, int32_t& left, int32_t& right) {
    const int16_t* taps = firBank.row[phase][at & 7];
    const int16_t* l = samples.left + (at & 8);
    const int16_t* r = samples.right + (at & 8);
    asm volatile(
        "wur.accx_0 %[zero]\n\t"
        "wur.accx_1 %[zero]\n\t"
        "ee.vld.128.ip q0, %[taps], 16\n\t"
        "ee.vld.128.ip q1, %[taps], 16\n\t"
        "ee.vld.128.ip q2, %[l], 16\n\t"
        "ee.vld.128.ip q3, %[l], 16\n\t"
        "ee.vmulas.s16.accx q0, q2\n\t"
        "ee.vmulas.s16.accx q1, q3\n\t"
        "ee.vld.128.ip q4, %[r], 16\n\t"
        "rur.accx_0 %[left]\n\t"
        "wur.accx_0 %[zero]\n\t"
        "wur.accx_1 %[zero]\n\t"
        "ee.vld.128.ip q5, %[r], 16\n\t"
        "ee.vmulas.s16.accx q0, q4\n\t"
        "ee.vmulas.s16.accx q1, q5\n\t"
        "rur.accx_0 %[right]"
        : [left] "=&a" (left), [right] "=&a" (right),
          [taps] "+&a" (taps), [l] "+&a" (l), [r] "+&a" (r)
        : [zero] "a" (0)
        : "memory");
}

// Run outside streaming. Compare the full accumulators, before rounding,
// against the original newest-first convolution. No live state is touched.
static __attribute__((noinline, unused)) bool simdSelfTest() {
    History samples{};
    uint32_t seed = 0x53464952u;
    for (unsigned n = 0; n < 96; ++n) {
        const unsigned at = n & 15;
        seed = seed * 1664525u + 1013904223u;
        int16_t l = extend12(seed & 4095u);
        int16_t r = extend12(seed >> 20);
        if (n < 16) {
            l = n == 0 ? 2047 : 0;
            r = n == 0 ? -2048 : 0;
        } else if (n < 48) {
            l = -2048;
            r = n & 1 ? 2047 : -2048;
        }
        samples.put(at, l, r);
        for (unsigned phase = 0; phase < 10; ++phase) {
            int32_t refL = 0, refR = 0, gotL, gotR;
            for (unsigned k = 0; k < 16; ++k) {
                const unsigned pos = (at + 16 - k) & 15;
                refL += samples.left[pos] * Fir[phase][k];
                refR += samples.right[pos] * Fir[phase][k];
            }
            filterStereo(samples, at, phase, gotL, gotR);
            if (gotL != refL || gotR != refR) return false;
        }
    }
    return true;
}

// The envelope remains valid until the current 108-pair packet is consumed.
static int16_t IRAM_ATTR __attribute__((optimize("O2"), unused)) renderSampleQ4(const uint8_t* envelope) {
    const uint8_t phase = interpolationPhase;
    interpolationPhase += 3;
    int32_t left, right;
    filterStereo(history, historyAt, phase, left, right);
    return mix((left + 512) >> 10, (right + 512) >> 10, envelope);
}

}  // namespace e32_pcm_tx_dsp
