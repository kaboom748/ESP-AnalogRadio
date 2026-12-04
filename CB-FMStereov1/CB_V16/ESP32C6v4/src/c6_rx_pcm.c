/* SPDX-License-Identifier: GPL-3.0-or-later
 * Fixed-point stereo decoder and PCMR framing, adapted from PCM12bitV5.
 */
#include "c6_rx_pcm.h"
#include <math.h>
#include <string.h>
#include "esp_attr.h"

#if C6_V4_RX_COMPENSATION
/* Centered L-R equalizer for the 40 kHz audio reconstructed from C6's
 * 120 kHz MPX. Configure measured Q10 taps via build_opt.h. */
#ifndef C6_V4_RX_TAP_NEW_Q10
#define C6_V4_RX_TAP_NEW_Q10 0
#endif
#ifndef C6_V4_RX_TAP_CENTER_Q10
#define C6_V4_RX_TAP_CENTER_Q10 1024
#endif
#ifndef C6_V4_RX_TAP_OLD_Q10
#define C6_V4_RX_TAP_OLD_Q10 0
#endif
#ifndef C6_V4_RX_HQ_ONLY
#define C6_V4_RX_HQ_ONLY 0
#endif
#if C6_V4_RX_HQ_ONLY != 0 && C6_V4_RX_HQ_ONLY != 1
#error "C6_V4_RX_HQ_ONLY must be 0 or 1"
#endif
#ifndef C6_V4_RX_CAL_CARRIER_HZ
#define C6_V4_RX_CAL_CARRIER_HZ 0
#endif
#ifndef C6_V4_RX_CAL_WINDOW_HZ
#define C6_V4_RX_CAL_WINDOW_HZ 1000
#endif
_Static_assert(C6_V4_RX_CAL_CARRIER_HZ >= 0 && C6_V4_RX_CAL_CARRIER_HZ <= UINT32_MAX &&
               C6_V4_RX_CAL_WINDOW_HZ >= 0 && C6_V4_RX_CAL_WINDOW_HZ <= UINT32_MAX,
               "RX calibration carrier and window must be nonnegative uint32 Hz");

#define RX_TAP_MAGNITUDE(tap) ((tap) < 0 ? -(int64_t)(tap) : (int64_t)(tap))
_Static_assert(RX_TAP_MAGNITUDE(C6_V4_RX_TAP_NEW_Q10) +
               RX_TAP_MAGNITUDE(C6_V4_RX_TAP_CENTER_Q10) +
               RX_TAP_MAGNITUDE(C6_V4_RX_TAP_OLD_Q10) <= 1536,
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
_Static_assert(RdsOffset + 2 * 15 == C6_RX_PCM_FRAME_SIZE, "PCMR layout mismatch");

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
    c6_rx_pcm_commit_cb_t commit;
    c6_rx_pcm_angle_cb_t angle;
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
    uint8_t *frame;
    uint16_t blend_target;
#if C6_V4_RX_COMPENSATION
    bool compensate;
    int32_t previous_sum, previous_difference, older_difference;
#endif
} decoder;

/* Keep the host selection across a PTT round trip. Before the first host
 * command on a new tune, the stereo pilot controls separation. */
static DRAM_ATTR int16_t requested_blend = -1;

static inline __attribute__((always_inline)) void update_blend_target(void)
{
    if (decoder.mono) decoder.blend_target = 0;
    else if (requested_blend >= 0) decoder.blend_target = (uint16_t)requested_blend;
    else decoder.blend_target = decoder.locked ? 256u : 0u;
}

void IRAM_ATTR c6_rx_pcm_set_blend(int percent)
{
    if (percent == -1) requested_blend = -1;
    else if ((unsigned)percent <= 100u)
        requested_blend = (int16_t)(((unsigned)percent * 256u + 50u) / 100u);
    else return;
    update_blend_target();
}

void c6_rx_pcm_prepare(unsigned profile, c6_rx_pcm_angle_cb_t angle)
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
    update_blend_target();
    decoder.angle = angle;
    decoder.correction.cosine = 4096;
}

#if C6_V4_RX_COMPENSATION
void c6_rx_pcm_select_compensation(unsigned profile, uint32_t carrier_hz)
{
    const uint32_t calibration_hz = C6_V4_RX_CAL_CARRIER_HZ;
    const uint32_t offset_hz = carrier_hz < calibration_hz ? calibration_hz - carrier_hz :
                                                          carrier_hz - calibration_hz;
    const bool matched_carrier = !calibration_hz || offset_hz <= C6_V4_RX_CAL_WINDOW_HZ;
    const bool matched_profile = C6_V4_RX_HQ_ONLY ? profile == 0 : !decoder.mono;
    decoder.compensate = matched_carrier && matched_profile;
}
#endif

void c6_rx_pcm_set_sink(uint8_t *frame, c6_rx_pcm_commit_cb_t commit, void *user)
{
    decoder.frame = frame;
    decoder.commit = commit;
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
    update_blend_target();
}

static inline __attribute__((always_inline)) uint32_t packed12(int32_t value)
{ return (uint32_t)(value < -2048 ? -2048 : value > 2047 ? 2047 : value) & 0xfffu; }

typedef struct { int32_t mono, stereo; } StereoFir;

/* Keep this fixed-point dot product separate from the pilot/RDS mixer.
 * On LX6, the inlined version spills mixer state around the unrolled FIR. */
static StereoFir IRAM_ATTR __attribute__((noinline))
stereo_fir(const int16_t *coefficients, const int16_t *sum,
           const int16_t *difference)
{
    StereoFir filtered = {0, 0};
#pragma GCC unroll 13
    for (unsigned tap = 0; tap < PhaseTaps; ++tap) {
        const int16_t coefficient = coefficients[tap];
        filtered.mono += coefficient * sum[PhaseTaps - 1u - tap];
        filtered.stereo += coefficient * difference[PhaseTaps - 1u - tap];
    }
    return filtered;
}

bool IRAM_ATTR c6_rx_pcm_sample(int32_t mpx, bool valid, uint16_t strength)
{
    const unsigned phase = decoder.phase;
    const unsigned history = decoder.history;
    if (!decoder.fill && !phase) {
        const uint32_t index = decoder.index;
        uint8_t *const frame = decoder.frame;
        frame[0] = 'P'; frame[1] = 'C'; frame[2] = 'M'; frame[3] = 'R';
        for (unsigned i = 0; i < 4; ++i) frame[4 + i] = index >> (8u * i);
        frame[8] = strength;
        frame[9] = ((strength >> 8) & 0x7fu) | (decoder.locked && !decoder.mono ? 0x80u : 0);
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
    ++decoder.rds_decimation;

    int16_t *sum_history = decoder.mono_history[phase];
    int16_t *difference_history = decoder.stereo_history[phase];
    sum_history[history + PhaseTaps] = sum_history[history] = (int16_t)mpx;
    difference_history[history + PhaseTaps] = difference_history[history] = (int16_t)difference;
    if (valid) {
        const int16_t *coefficients = decoder.taps[phase];
        const int16_t *sum = sum_history + history + 1u;
        if (decoder.mono) {
            int32_t mono = 0;
#pragma GCC unroll 13
            for (unsigned tap = 0; tap < PhaseTaps; ++tap)
                mono += coefficients[tap] * sum[PhaseTaps - 1u - tap];
            decoder.sum += mono;
        } else {
            const StereoFir filtered = stereo_fir(coefficients, sum, difference_history + history + 1u);
            decoder.sum += filtered.mono;
            decoder.difference += filtered.stereo;
        }
    }
    if (++decoder.pilot_ticks == 128) {
        decoder.pilot_ticks = 0;
        update_pilot();
    }
    if (++decoder.phase < 3) return false;
    decoder.phase = 0;
    if (++decoder.history == PhaseTaps) decoder.history = 0;
    return true;
}

/* RDS's factor of 24 is a multiple of the audio factor of three. The
 * integrators stay fixed until the next MPX call, so packing both outputs
 * on the intervening IQ slot produces the exact same frame. */
void IRAM_ATTR c6_rx_pcm_finish(void)
{
    if (decoder.rds_decimation == 24) {
        decoder.rds_decimation = 0;
        decoder.frame[RdsOffset + decoder.rds_offset++] = rds_output(&decoder.rds_i);
        decoder.frame[RdsOffset + decoder.rds_offset++] = rds_output(&decoder.rds_q);
    }
    const uint16_t target = decoder.blend_target;
    if (decoder.blend < target) ++decoder.blend;
    else if (decoder.blend > target) --decoder.blend;
#if C6_V4_RX_COMPENSATION
    int32_t audio_difference = decoder.difference >> 10;
    int32_t mono = decoder.sum >> 10;
    if (decoder.compensate) {
        /* The largest upstream absolute audio tap sum is 30221. Its int16_t
         * inputs and the 1536 Q10 cap keep this accumulator within int32_t. */
        const int32_t equalized = C6_V4_RX_TAP_NEW_Q10 * audio_difference +
                                  C6_V4_RX_TAP_CENTER_Q10 * decoder.previous_difference +
                                  C6_V4_RX_TAP_OLD_Q10 * decoder.older_difference;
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
        decoder.frame = decoder.commit(decoder.user);
        decoder.fill = 0;
        decoder.rds_offset = 0;
    }
}
