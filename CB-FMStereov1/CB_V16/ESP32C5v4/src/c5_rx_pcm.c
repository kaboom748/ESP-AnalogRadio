/* SPDX-License-Identifier: GPL-3.0-or-later
 * Fixed-point stereo decoder and PCMR framing, adapted from PCM12bitV5.
 */
#include "c5_rx_pcm.h"
#include <math.h>
#include <string.h>
#include "esp_attr.h"

#if C5_V4_RX_COMPENSATION
/* Centered L-R equalizer at 40 kHz. Supply measured Q10 taps via build_opt.h.
 * Unity is the starting point for bench calibration. */
#ifndef C5_V4_RX_TAP_NEW_Q10
#define C5_V4_RX_TAP_NEW_Q10 0
#endif
#ifndef C5_V4_RX_TAP_CENTER_Q10
#define C5_V4_RX_TAP_CENTER_Q10 1024
#endif
#ifndef C5_V4_RX_TAP_OLD_Q10
#define C5_V4_RX_TAP_OLD_Q10 0
#endif
#ifndef C5_V4_RX_HQ_ONLY
#define C5_V4_RX_HQ_ONLY 0
#endif
#if C5_V4_RX_HQ_ONLY != 0 && C5_V4_RX_HQ_ONLY != 1
#error "C5_V4_RX_HQ_ONLY must be 0 or 1"
#endif
#ifndef C5_V4_RX_CAL_CARRIER_HZ
#define C5_V4_RX_CAL_CARRIER_HZ 0
#endif
#ifndef C5_V4_RX_CAL_WINDOW_HZ
#define C5_V4_RX_CAL_WINDOW_HZ 1000
#endif
_Static_assert(C5_V4_RX_CAL_CARRIER_HZ >= 0 && C5_V4_RX_CAL_WINDOW_HZ >= 0,
               "RX calibration carrier and window must be nonnegative Hz");

#define RX_TAP_MAGNITUDE(tap) ((tap) < 0 ? -(int64_t)(tap) : (int64_t)(tap))
_Static_assert(RX_TAP_MAGNITUDE(C5_V4_RX_TAP_NEW_Q10) +
               RX_TAP_MAGNITUDE(C5_V4_RX_TAP_CENTER_Q10) +
               RX_TAP_MAGNITUDE(C5_V4_RX_TAP_OLD_Q10) <= 1536,
               "RX equalizer gain bound is 1.5 (sum of absolute Q10 taps)");
#undef RX_TAP_MAGNITUDE
#endif

enum {
    HeaderBytes = 10,
    FramePairs = 120,
    RdsOffset = HeaderBytes + 3 * FramePairs,
    PhaseTaps = 13,
    OscillatorPeriod = 120,
};
_Static_assert(RdsOffset + 2 * 15 == C5_RX_PCM_FRAME_SIZE, "PCMR layout mismatch");

typedef struct { int16_t sine, cosine; } Phasor;
typedef struct { Phasor pilot, stereo, rds; } Carriers;
static DRAM_ATTR Phasor oscillators[OscillatorPeriod];
static DRAM_ATTR Carriers carriers[OscillatorPeriod];
static bool oscillator_tables_ready;

/* Phase rows run in input time order. The HQ filter passes 14.2 kHz audio
 * and places a zero at the 19 kHz pilot. MONO shares this audio response. */
static DRAM_ATTR const int16_t hq_taps[3][PhaseTaps] = {
    {-38, 135, -321, 629, -1156, 2698, 3930, -467, -13, 135, -131, 82, -34},
    {-68, 194, -388, 624, -855, 1026, 4373, 1026, -855, 624, -388, 194, -68},
    {-34, 82, -131, 135, -13, -467, 3930, 2698, -1156, 629, -321, 135, -38},
};
static DRAM_ATTR const int16_t robust_taps[3][PhaseTaps] = {
    {-46, 42, 178, -406, -99, 2460, 3141, 616, -563, 60, 126, -50, -10},
    {-28, -22, 188, -158, -491, 1539, 3392, 1539, -491, -158, 188, -22, -28},
    {-10, -50, 126, 60, -563, 616, 3141, 2460, -99, -406, 178, 42, -46},
};

typedef struct {
    uint32_t integrator[3], delay[3];
} RdsCic;

static DRAM_ATTR struct {
    c5_rx_pcm_emit_cb_t emit;
    c5_rx_pcm_angle_cb_t angle;
    void *user;
    const int16_t (*taps)[PhaseTaps];
    uint32_t index;
    uint16_t blend, missed_pilot_updates;
    uint8_t fill, oscillator, phase, history, pilot_ticks, pilot_confidence,
        pilot_rotation, rds_decimation, rds_offset;
    bool mono, locked, have_pilot_phase;
    Phasor correction;
    int32_t pilot_i, pilot_q, pilot_i2, pilot_q2, sum, difference;
    RdsCic rds_i, rds_q;
    int16_t mono_history[3][2 * PhaseTaps], stereo_history[3][2 * PhaseTaps];
    uint8_t frame[C5_RX_PCM_FRAME_SIZE];
#if C5_V4_RX_COMPENSATION
    bool compensate;
    int32_t previous_sum, previous_difference, older_difference;
#endif
} decoder;

/* This target survives a PTT round trip. A fresh tune restores the pilot-based
 * default so older hosts that never send BLEND keep their original behavior. */
static DRAM_ATTR int16_t requested_blend = -1;

void IRAM_ATTR c5_rx_pcm_set_blend(int percent)
{
    if (percent == -1) requested_blend = -1;
    else if ((unsigned)percent <= 100u)
        requested_blend = (int16_t)((percent * 256 + 50) / 100);
}

void c5_rx_pcm_prepare(unsigned profile, c5_rx_pcm_angle_cb_t angle)
{
    if (!oscillator_tables_ready) {
        for (unsigned i = 0; i < OscillatorPeriod; ++i) {
            const float theta = (6.2831853071795864769f / OscillatorPeriod) * i;
            oscillators[i] = (Phasor){(int16_t)lroundf(4096.0f * sinf(theta)),
                                       (int16_t)lroundf(4096.0f * cosf(theta))};
        }
        for (unsigned i = 0; i < OscillatorPeriod; ++i) {
            carriers[i] = (Carriers){oscillators[(19u * i) % OscillatorPeriod],
                                     oscillators[(38u * i) % OscillatorPeriod],
                                     oscillators[(57u * i) % OscillatorPeriod]};
        }
        oscillator_tables_ready = true;
    }
    memset(&decoder, 0, sizeof(decoder));
    decoder.taps = profile == 1u ? robust_taps : hq_taps;
    decoder.mono = profile == 2u;
    decoder.angle = angle;
    decoder.correction.cosine = 4096;
    decoder.frame[0] = 'P'; decoder.frame[1] = 'C';
    decoder.frame[2] = 'M'; decoder.frame[3] = 'R';
}

#if C5_V4_RX_COMPENSATION
void c5_rx_pcm_select_compensation(unsigned profile, uint64_t carrier_hz)
{
    const uint64_t calibration_hz = C5_V4_RX_CAL_CARRIER_HZ;
    const uint64_t offset_hz = carrier_hz < calibration_hz ? calibration_hz - carrier_hz :
                                                          carrier_hz - calibration_hz;
    const bool matched_carrier = !calibration_hz || offset_hz <= C5_V4_RX_CAL_WINDOW_HZ;
    const bool matched_profile = C5_V4_RX_HQ_ONLY ? profile == 0 : !decoder.mono;
    decoder.compensate = matched_carrier && matched_profile;
}
#endif

void c5_rx_pcm_set_sink(c5_rx_pcm_emit_cb_t emit, void *user)
{
    decoder.emit = emit;
    decoder.user = user;
}

static inline __attribute__((always_inline)) void rds_input(RdsCic *cic, int32_t sample)
{
    /* CIC differences use modular arithmetic; the final signed value fits. */
    cic->integrator[0] += (uint32_t)sample;
    cic->integrator[1] += cic->integrator[0];
    cic->integrator[2] += cic->integrator[1];
}

static inline __attribute__((always_inline)) uint8_t rds_output(RdsCic *cic)
{
    uint32_t value = cic->integrator[2];
    for (unsigned stage = 0; stage < 3; ++stage) {
        const uint32_t previous = value;
        value -= cic->delay[stage];
        cic->delay[stage] = previous;
    }
    const int32_t code = (int32_t)value >> 16;
    return (uint8_t)(code < -127 ? -127 : code > 127 ? 127 : code);
}

static inline __attribute__((always_inline)) unsigned magnitude(int32_t n)
{ return (unsigned)(n < 0 ? -n : n); }

static void IRAM_ATTR update_pilot(void)
{
    const int32_t i = decoder.pilot_i2 >> 12;
    const int32_t q = decoder.pilot_q2 >> 12;
    const bool present = magnitude(i) + magnitude(q) >= 32u;
    bool coherent = false;
    if (present) {
        const uint16_t double_phase = (uint16_t)(2 * decoder.angle(i, q, 1, 0));
        unsigned rotation = ((uint32_t)double_phase * OscillatorPeriod + 32768u) >> 16;
        if (rotation == OscillatorPeriod) rotation = 0;
        const unsigned drift = magnitude((int32_t)rotation - decoder.pilot_rotation);
        coherent = !decoder.have_pilot_phase || drift <= 8u || drift >= 112u;
        if (coherent) decoder.correction = oscillators[rotation];
        decoder.pilot_rotation = rotation;
    }
    decoder.have_pilot_phase = present;
    if (coherent) {
        decoder.missed_pilot_updates = 0;
        if (decoder.pilot_confidence < 48) ++decoder.pilot_confidence;
        if (decoder.pilot_confidence == 48) decoder.locked = true;
    } else if (decoder.locked) {
        /* Revert to mono only after 0.4 s, to ride through narrow fades. */
        if (++decoder.missed_pilot_updates == 375u) {
            decoder.locked = false;
            decoder.pilot_confidence = 0;
        }
    } else {
        decoder.pilot_confidence = decoder.pilot_confidence < 4u ? 0 : decoder.pilot_confidence - 4u;
    }
}

static inline __attribute__((always_inline)) uint32_t packed12(int32_t value)
{ return (uint32_t)(value < -2048 ? -2048 : value > 2047 ? 2047 : value) & 0xfffu; }

void IRAM_ATTR c5_rx_pcm_sample(int32_t mpx, bool valid, uint16_t strength)
{
    const unsigned phase = decoder.phase;
    const unsigned history = decoder.history;
    if (!decoder.fill && !phase) {
        const uint32_t index = decoder.index;
        for (unsigned i = 0; i < 4; ++i) decoder.frame[4 + i] = index >> (8u * i);
        decoder.frame[8] = strength;
        decoder.frame[9] = ((strength >> 8) & 0x7fu) | (decoder.locked && !decoder.mono ? 0x80u : 0);
    }

    const Carriers *tone = &carriers[decoder.oscillator];
    if (++decoder.oscillator == OscillatorPeriod) decoder.oscillator = 0;
    int32_t difference = 0;
    if (!valid) mpx = 0;
    decoder.pilot_i += (mpx * tone->pilot.sine - decoder.pilot_i) >> 10;
    decoder.pilot_q += (mpx * tone->pilot.cosine - decoder.pilot_q) >> 10;
    decoder.pilot_i2 += (decoder.pilot_i - decoder.pilot_i2) >> 10;
    decoder.pilot_q2 += (decoder.pilot_q - decoder.pilot_q2) >> 10;
    rds_input(&decoder.rds_i, (mpx * tone->rds.cosine) >> 12);
    rds_input(&decoder.rds_q, (mpx * tone->rds.sine) >> 12);
    if (valid && !decoder.mono) {
        const Phasor correction = decoder.correction;
        const int32_t carrier = (tone->stereo.sine * correction.cosine +
                                 tone->stereo.cosine * correction.sine) >> 12;
        difference = (mpx * carrier) >> 11;
    }
    if (++decoder.rds_decimation == 24) {
        decoder.rds_decimation = 0;
        decoder.frame[RdsOffset + decoder.rds_offset++] = rds_output(&decoder.rds_i);
        decoder.frame[RdsOffset + decoder.rds_offset++] = rds_output(&decoder.rds_q);
    }

    int16_t *sum_history = decoder.mono_history[phase];
    int16_t *difference_history = decoder.stereo_history[phase];
    sum_history[history + PhaseTaps] = sum_history[history] = (int16_t)mpx;
    difference_history[history + PhaseTaps] = difference_history[history] = (int16_t)difference;
    if (valid) {
        const int16_t *coefficients = decoder.taps[phase];
        const int16_t *sum = sum_history + history + PhaseTaps;
        int32_t m = 0, d = 0;
        if (decoder.mono) {
#pragma GCC unroll 13
            for (unsigned tap = 0; tap < PhaseTaps; ++tap) m += coefficients[tap] * *sum--;
        } else {
            const int16_t *diff = difference_history + history + PhaseTaps;
#pragma GCC unroll 13
            for (unsigned tap = 0; tap < PhaseTaps; ++tap) {
                const int16_t coefficient = coefficients[tap];
                m += coefficient * *sum--;
                d += coefficient * *diff--;
            }
        }
        decoder.sum += m;
        decoder.difference += d;
    }
    if (++decoder.pilot_ticks == 128) {
        decoder.pilot_ticks = 0;
        update_pilot();
    }
    if (++decoder.phase < 3) return;

    decoder.phase = 0;
    if (++decoder.history == PhaseTaps) decoder.history = 0;
    const uint16_t target = requested_blend >= 0 ? (uint16_t)requested_blend :
                            (decoder.locked ? 256u : 0u);
    if (decoder.blend < target) ++decoder.blend;
    else if (decoder.blend > target) --decoder.blend;
#if C5_V4_RX_COMPENSATION
    int32_t audio_difference = decoder.difference >> 10;
    int32_t mono = decoder.sum >> 10;
    if (decoder.compensate) {
        /* The largest upstream audio FIR absolute tap sum is 30221. Its
         * int16_t inputs and this FIR's 1536 cap keep the products in int32_t. */
        const int32_t equalized = C5_V4_RX_TAP_NEW_Q10 * audio_difference +
                                  C5_V4_RX_TAP_CENTER_Q10 * decoder.previous_difference +
                                  C5_V4_RX_TAP_OLD_Q10 * decoder.older_difference;
        decoder.older_difference = decoder.previous_difference;
        decoder.previous_difference = audio_difference;
        audio_difference = (equalized + 512) >> 10;

        const int32_t delayed_sum = decoder.previous_sum;
        decoder.previous_sum = mono;
        mono = delayed_sum;
    }
    const int32_t stereo = (audio_difference * decoder.blend) >> 8;
#else
    const int32_t stereo = ((decoder.difference >> 10) * decoder.blend) >> 8;
    const int32_t mono = decoder.sum >> 10;
#endif
    const uint32_t left = packed12((mono + stereo + 64) >> 7);
    const uint32_t right = packed12((mono - stereo + 64) >> 7);
    uint8_t *packed = decoder.frame + HeaderBytes + 3u * decoder.fill;
    packed[0] = left;
    packed[1] = (left >> 8) | (right << 4);
    packed[2] = right >> 4;
    decoder.sum = 0;
    decoder.difference = 0;
    ++decoder.index;
    if (++decoder.fill == FramePairs) {
        decoder.emit(decoder.frame, decoder.user);
        decoder.fill = 0;
        decoder.rds_offset = 0;
    }
}
