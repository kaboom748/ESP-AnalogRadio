#pragma once

#include "pilot_tracker.h"
#include "ssb_tx_audio.h"

class SsbRxAudio {
public:
    static constexpr uint32_t InputRate = 48000;
    static constexpr uint32_t OutputRate = 40000;
    static constexpr unsigned WideBandwidthHz = 12000;

    void reset(bool lsb, int32_t offsetMilliHz, unsigned width) {
        const bool wide = width == WideBandwidthHz;
        const unsigned profile = wide ? 3 : width == 2400 ? 0 : width == 3600 ? 2 : 1;
        high_.reset({16226,-32452,16226,-32450,16069});
        for (unsigned section = 0; section < LowpassSections; ++section) {
            low_[section].reset(lowpass_[profile][section]);
        }
        quadrature_.reset(wide);
        wide_ = wide;
        notchFirst_ = {};
        notchSecond_ = {};
        notchSlot_ = 0;
        interpolation_ = wide ? wideInterpolation_ : cubic_;
        for (int32_t& value : history_) value = 0;
        previousI_ = previousQ_ = 0;
        signal_ = phase_ = lane_ = 0;
        // Move the chosen carrier to DC before separating the sidebands.
        step_ = uint32_t(-int64_t(offsetMilliHz) * 4294967296LL / (InputRate * 1000));
        lower_ = lsb;
    }

    bool IRAM_ATTR sample(int16_t i, int16_t q, bool valid, int16_t& pcm) {
        if (valid) {
            previousI_ = i;
            previousQ_ = q;
        } else {
            previousI_ = previousI_ * 31 / 32;
            previousQ_ = previousQ_ * 31 / 32;
        }
        const int32_t inI = previousI_;
        const int32_t inQ = previousQ_;
        const int32_t level = (inI < 0 ? -inI : inI) + (inQ < 0 ? -inQ : inQ);
        signal_ += level * 16 - (signal_ >> 5);
        phase_ += step_;
        const unsigned angle = phase_ >> 20;
        const int32_t sine = SsbPilotDetail::sine(angle);
        const int32_t cosine = SsbPilotDetail::sine(angle + 1024);
        int32_t a, b;
        quadrature_.process((inI * cosine - inQ * sine) >> 11,
                            (inI * sine + inQ * cosine) >> 11, a, b);
        const int32_t sum = lower_ ? (a + b) : (a - b);
        int32_t mono = high_.process(sum);
        if (wide_) {
            mono = notchSecond_.process(notchFirst_.process(mono, notchSlot_), notchSlot_);
            notchSlot_ ^= 1u;
        }
        for (Biquad& section : low_) mono = section.process(mono);

        history_[0] = history_[1];
        history_[1] = history_[2];
        history_[2] = history_[3];
        history_[3] = mono;
        lane_ += 5;
        if (lane_ < 6) return false;
        lane_ -= 6;
        const int16_t* tap = interpolation_[lane_];
        const int32_t interpolated = tap[0] * history_[0] + tap[1] * history_[1] +
                                     tap[2] * history_[2] + tap[3] * history_[3];
        // Restore the original IQ10-to-audio gain: four PCM12 codes per I/Q count.
        const int32_t scaled = (interpolated + 8192 - (interpolated < 0)) >> 14;
        pcm = scaled < -2048 ? -2048 : scaled > 2047 ? 2047 : scaled;
        return true;
    }

    unsigned signal() const {
        const unsigned value = unsigned(signal_) >> 4;
        return value > 32767 ? 32767 : value;
    }

private:
    struct Coefficients { int16_t b0, b1, b2, a1, a2; };
    struct Biquad {
        Coefficients c;
        int32_t z1, z2, residue;

        void reset(Coefficients value) {
            c = value;
            z1 = z2 = residue = 0;
        }

        inline __attribute__((always_inline)) int32_t process(int32_t x) {
            // Q14 transposed direct form II. Preserve four fractional PCM bits.
            const int32_t accumulated = c.b0 * x + z1 + residue;
            const int32_t next = (accumulated + 8192) >> 14;
            residue = accumulated - next * 16384;
            z1 = c.b1 * x - c.a1 * next + z2;
            z2 = c.b2 * x - c.a2 * next;
            return next;
        }
    };

    struct PilotNotch {
        int32_t input[2], removed[2], residue[2];

        inline __attribute__((always_inline)) int32_t process(int32_t x, unsigned slot) {
            // Each section is (63/64)*(1+z^-2)/(1+(31/32)*z^-2).
            // Run the two parity lanes separately to place the zero at Fs/4.
            // Keep four extra state bits to avoid a residual carrier from rounding.
            const int32_t previous = removed[slot];
            const int32_t sum = 16 * (x - input[slot]) + 2 * previous + residue[slot];
            const int32_t adjustment = (sum + 32) >> 6;
            residue[slot] = sum - adjustment * 64;
            input[slot] = x;
            removed[slot] = adjustment - previous;
            return x - ((removed[slot] + 8) >> 4);
        }
    };

    // Tenth-order elliptic profiles at 48 kSa/s, in Q14 second-order
    // sections. The design passband edge is 99% of the selected width
    // (0.24 dB ripple and 67 dB stopband). Lower-Q sections run first.
    static constexpr unsigned LowpassSections = 5;
    static constexpr Coefficients lowpass_[4][LowpassSections] = {
        {{184,-123,184,-29514,13383}, {2737,-4737,2737,-30045,14398},
         {8040,-14872,8040,-30571,15396}, {12224,-22975,12224,-30888,15977},
         {14137,-26694,14137,-31082,16277}},
        {{204,-76,204,-28975,12932}, {2765,-4536,2765,-29483,14093},
         {8056,-14476,8056,-29990,15241}, {12232,-22470,12232,-30301,15912},
         {14149,-26155,14149,-30502,16260}},
        {{251,35,251,-27894,12062}, {2845,-4073,2845,-28272,13506},
         {8112,-13553,8112,-28657,14943}, {12265,-21265,12265,-28906,15788},
         {14181,-24852,14181,-29099,16227}},
        // Bilinear frequency transform of the 3.6 kHz profile to 12 kHz.
        {{1573,2845,1573,-15034,4808}, {5622,5439,5622,-8947,9255},
         {10541,4588,10541,-3783,13059}, {13678,2898,13678,-1179,15058},
         {15084,2031,15084,-206,16038}},
    };
    // Cubic 5:6 conversion to the V16 PCMR cadence.
    static constexpr int16_t cubic_[5][4] = {
        {0,0,4096,0}, {-66,688,3736,-262}, {-197,1737,2851,-295},
        {-295,2851,1737,-197}, {-262,3736,688,-66}
    };
    // Four-tap fractional delays fitted for the wider audio band. All five
    // phases sum to unity and keep the same timing and work as the cubic bank.
    static constexpr int16_t wideInterpolation_[5][4] = {
        {0,0,4096,0}, {-202,936,3649,-287}, {-350,1945,2894,-393},
        {-393,2894,1945,-350}, {-287,3649,936,-202}
    };

    SsbQuadrature<InputRate> quadrature_;
    Biquad high_, low_[LowpassSections];
    PilotNotch notchFirst_, notchSecond_;
    const int16_t (*interpolation_)[4];
    int32_t history_[4];
    int32_t previousI_, previousQ_, signal_;
    uint32_t phase_, step_;
    unsigned lane_, notchSlot_;
    bool lower_, wide_;
};
