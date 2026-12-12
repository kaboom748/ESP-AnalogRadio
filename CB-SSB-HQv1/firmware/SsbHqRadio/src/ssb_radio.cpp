#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <esp8266_peri.h>
extern "C" {
#include "user_interface.h"
}

#include "ssb_radio.h"
#include "ssb_wire.h"

namespace SsbRadio {
namespace {

constexpr uint32_t CpuMHz = 160;
constexpr uint32_t SampleRate = SsbWire::AudioSampleRate;
constexpr uint32_t SampleCycles = CpuMHz * 1000000 / SampleRate;
constexpr uint32_t SampleCycleRemainder = CpuMHz * 1000000 % SampleRate;
constexpr unsigned RadioChannel = 7;
constexpr int32_t QuantizerUnit = 1 << 16;
constexpr int32_t CarrierQ16 = 4 * QuantizerUnit; // 2442 MHz + 4 * 78.125 kHz.
constexpr int32_t MaxTrimMilliHz = 38000000;
constexpr uint16_t Silence = 0x8000;
constexpr uint16_t MaxAttenuation = 127 * 256;
constexpr uint32_t DualAskBackoffQ8 = 6345; // 6.02 dB per NCO.
constexpr uint32_t SpiTailCycles = 1150;
constexpr int32_t SpiStepGuardCycles = 192;
constexpr int32_t ToneWriteGuardCycles = 160;
constexpr int32_t MinPulseBudgetCycles = 80;
constexpr int32_t PhaseThreshold = 20 * QuantizerUnit;
constexpr int32_t PhaseLimit = 1 << 29;

constexpr uint32_t Tone1 = 0x600005b8u;
constexpr uint32_t Tone2 = 0x600005bcu;
constexpr uint32_t Tone3 = 0x600005c4u;
constexpr uint32_t PBusCommand = 0x60000594u;
constexpr uint32_t PBusStatus = 0x600005a0u;
constexpr uint32_t RxControl = 0x60009b08u;
constexpr uint32_t RxStop = 0x08000000u;
constexpr uint32_t MacInterruptEnable = 0x3ff20c18u;
constexpr uint32_t WatchdogFeed = 0x60000914u;
constexpr uint32_t CodeMask = 0x000003ffu;
constexpr uint32_t ScaleMask = 0x0003fc00u;
constexpr uint32_t Gate = 0x00040000u;
constexpr uint32_t ToneUpperMask = 0xf0000000u;
constexpr unsigned ScaleShift = 10;
constexpr uint32_t SlaveMode = SPISE | SPISBE;
constexpr uint32_t OtherSpiDone = SPISRSIS | SPISWSIS | SPISRBIS | SPISTRIS;
constexpr unsigned FrameWords = SsbWire::PacketSize / sizeof(uint32_t);
constexpr unsigned QueueSize = 1024;
constexpr unsigned QueueMask = QueueSize - 1;
constexpr unsigned PrefillSamples = 864;
constexpr uint32_t PrefillTimeout = 1500;

struct CrcTable {
    uint16_t value[256] = {};
    constexpr CrcTable() {
        for (unsigned n = 0; n < 256; ++n) {
            uint16_t crc = n << 8;
            for (unsigned bit = 0; bit < 8; ++bit) {
                crc = (crc << 1) ^ ((crc & 0x8000u) ? 0x1021u : 0u);
            }
            value[n] = crc;
        }
    }
};
constexpr CrcTable crcTable{};

static_assert(FrameWords == 15 && SsbWire::SamplesPerPacket == 12, "SPI payload layout");
static_assert((QueueSize & QueueMask) == 0, "Power-of-two sample queue");

using SetTxClock = void (*)(int);
using SetAnalogueScale = uint8_t (*)(uint8_t);
using ReadPBus = uint32_t (*)(uint32_t, uint32_t);
const SetTxClock setTxClock = reinterpret_cast<SetTxClock>(0x4000650cu);
const SetAnalogueScale setAnalogueScale = reinterpret_cast<SetAnalogueScale>(0x4000678cu);
const ReadPBus readPBus = reinterpret_cast<ReadPBus>(0x400074d8u);

struct PolarSample {
    uint16_t attenuation;
    int16_t phaseIncrement;
};
static_assert(sizeof(PolarSample) == 4, "Packed polar sample");

struct RadioRegisters {
    uint32_t tone1, tone2, tone3, pbus, rx;
    uint16_t path2, path7, path1, path6;
};

struct Statistics {
    uint32_t samples, toneWrites, peakLate, crcFailures, underruns, deadlines;
    unsigned spiSteps, spiDeferred, spiFrames, lastSpiPhase;
    int32_t peakSpiSlack;
};

struct PolarModulator {
    int32_t phaseError = 0;
    int32_t activeCode = 0;
    int32_t previousTarget = 0;
    uint32_t lastToneCycle = 0;
    uint16_t askError = 0;
    bool phaseActive = false;
};

PolarSample queue[QueueSize];
uint32_t head = 0;
uint32_t tail = 0;
uint32_t frame[FrameWords];
uint16_t partialCrc = 0xffff;
unsigned frameWord = 0;
enum class FramePhase : uint8_t { Read, ReadWord, Checksum, Rearm, Validate, Copy, Trim, Commit, Ack };
FramePhase framePhase = FramePhase::Read;
uint8_t pendingSamples = 0;
uint8_t copiedSamples = 0;
bool ending = false;
bool rfReady = false;
bool lowerSideband = false;
bool reportPending = false;
uint8_t power = 63;
uint8_t session = 0;
uint16_t accepted = 0xffff;
uint8_t state = SsbWire::Idle;
uint32_t tonePrefix = 0;
uint32_t tone2Upper = 0;
int32_t trimQ16 = 0;
RadioRegisters saved{};
Statistics stats{};

inline __attribute__((always_inline)) uint32_t readReg(uint32_t address) {
    return *reinterpret_cast<volatile uint32_t *>(address);
}

inline __attribute__((always_inline)) void writeReg(uint32_t address, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(address) = value;
}

inline __attribute__((always_inline)) void barrier() {
    asm volatile("memw" ::: "memory");
}

inline __attribute__((always_inline)) uint32_t cycles() {
    uint32_t count;
    asm volatile("rsr.ccount %0" : "=a"(count));
    return count;
}

inline __attribute__((always_inline)) void writeTonePair(uint32_t first, uint32_t second) {
    asm volatile("s32i %0,%2,0\n\ts32i %1,%2,4\n\tmemw"
                 :: "a"(first), "a"(second), "a"(Tone1) : "memory");
}

inline __attribute__((always_inline)) void writePolarTone(uint32_t first) {
    writeTonePair(first, tone2Upper | (first & ~ToneUpperMask));
}

inline __attribute__((always_inline)) void gateOff() {
    writeTonePair(readReg(Tone1) & ~Gate, readReg(Tone2) & ~Gate);
}

bool writePBus(uint8_t reg, uint8_t bank, uint16_t value) {
    const uint32_t cmd = (readReg(PBusCommand) & 0xffff0001u) |
                         (uint32_t(bank) << 14) | (uint32_t(value) << 5) |
                         (uint32_t(reg) << 2) | 2u;
    writeReg(PBusCommand, cmd);
    barrier();
    const uint32_t start = micros();
    bool ok = true;
    while (readReg(PBusStatus) & 0x80000000u) {
        if (uint32_t(micros() - start) > 2500u) {
            ok = false;
            break;
        }
        yield();
    }
    writeReg(PBusCommand, readReg(PBusCommand) & ~2u);
    barrier();
    return ok;
}

void releaseRf() {
    gateOff();
    setTxClock(0);
    writeReg(PBusCommand, readReg(PBusCommand) | 1u);
    barrier();
    writePBus(6, 1, saved.path6);
    writePBus(1, 1, saved.path1);
    writePBus(7, 1, saved.path7);
    writePBus(2, 1, saved.path2);
    writeReg(Tone1, saved.tone1 & ~Gate);
    writeReg(Tone2, saved.tone2 & ~Gate);
    writeReg(Tone3, saved.tone3 & ~Gate);
    writeReg(RxControl, saved.rx);
    writeReg(PBusCommand, saved.pbus & ~2u);
    barrier();
    WiFi.mode(WIFI_OFF);
}

bool prepareRf() {
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    WiFi.disconnect(true, false);
    WiFi.mode(WIFI_OFF);
    delay(50);
    if (!WiFi.mode(WIFI_STA)) return false;
    wifi_station_set_auto_connect(0);
    wifi_station_disconnect();
    if (!wifi_set_sleep_type(NONE_SLEEP_T)) return false;
    delay(100);
    if (!wifi_set_channel(RadioChannel)) return false;
    delay(40);
    if (wifi_get_channel() != RadioChannel || WiFi.status() == WL_CONNECTED) return false;
    saved = {readReg(Tone1), readReg(Tone2), readReg(Tone3), readReg(PBusCommand), readReg(RxControl),
             uint16_t(readPBus(2, 1) & 0x1ffu), uint16_t(readPBus(7, 1) & 0x1ffu),
             uint16_t(readPBus(1, 1) & 0x1ffu), uint16_t(readPBus(6, 1) & 0x1ffu)};
    writeReg(RxControl, saved.rx | RxStop);
    writeReg(PBusCommand, saved.pbus | 1u);
    barrier();
    if (!writePBus(2, 1, 1) || !writePBus(7, 1, 95) ||
        !writePBus(1, 1, 127) || !writePBus(6, 1, 127)) {
        releaseRf();
        return false;
    }
    // The FM stereo radio mirrors the lower 28 bits when arming its two NCOs.
    // Keep the oscillator-specific upper bits and preload the same gated word.
    tonePrefix = readReg(Tone1) & ~(CodeMask | ScaleMask | Gate);
    tone2Upper = readReg(Tone2) & ToneUpperMask;
    writePolarTone(tonePrefix | (CarrierQ16 >> 16));
    writeReg(Tone3, readReg(Tone3) & ~Gate);
    barrier();
    setTxClock(0);
    return true;
}

inline __attribute__((always_inline)) void publishStatus() {
    const uint32_t free = QueueSize - (head - tail);
    const uint32_t credit = free > 255u ? 255u : free;
    SPI1WS = uint32_t(accepted) | (credit << 16) | ((0xa0u | state) << 24);
}

inline __attribute__((always_inline)) void rearmSpi() {
    SPI1S = SlaveMode | SPISSRES;
    SPI1S = SlaveMode;
}

void configureSpi() {
    pinMode(SS, SPECIAL);
    pinMode(SCK, SPECIAL);
    pinMode(MOSI, SPECIAL);
    pinMode(MISO, SPECIAL);
    // Match the WEMOS SPI v2 slave's 0x02 write and 0x04 read-status format.
    SPI1S = SlaveMode | SPISSRES;
    SPI1U = SPIUCOMMAND | SPIUSSE;
    SPI1CLK = 0;
    SPI1U2 = 7u << SPILCOMMAND;
    SPI1S1 = (31u << SPIS1LSTA) | ((SsbWire::PacketSize * 8 - 1) << SPIS1LBUF) |
             (7u << SPIS1LWBA) | (7u << SPIS1LRBA) | SPIS1RSTA;
    SPI1P = 1u << 19;
    SPI1C2 = (2u << SPIC2MOSIDN_S) | (1u << SPIC2MISODM_S);
    SPI1CMD = SPIBUSY;
    SPI1S = SlaveMode;
    publishStatus();
}

inline __attribute__((always_inline)) int32_t quantizeTrim(int32_t milliHz) {
    if (milliHz > MaxTrimMilliHz) milliHz = MaxTrimMilliHz;
    if (milliHz < -MaxTrimMilliHz) milliHz = -MaxTrimMilliHz;
    const uint32_t magnitude = uint32_t(milliHz < 0 ? -milliHz : milliHz);
    // 14074 / 2^24 approximates 65536 / 78125000. Shift before
    // multiplying to retain a 32-bit product over the full trim range.
    const int32_t q16 = int32_t((((magnitude + 128u) >> 8) * 14074u + 32768u) >> 16);
    return milliHz < 0 ? -q16 : q16;
}

void IRAM_ATTR complete(uint8_t outcome) {
    state = outcome;
    stats.lastSpiPhase = unsigned(framePhase);
    framePhase = FramePhase::Read;
    frameWord = 0;
    gateOff();
    reportPending = true;
    publishStatus();
}

void IRAM_ATTR processFrame() {
    const auto *bytes = reinterpret_cast<const uint8_t *>(frame);
    const uint8_t id = bytes[SsbWire::SessionOffset];
    if (bytes[0] != SsbWire::Magic || !id ||
        SsbWire::readU16(bytes + SsbWire::ChecksumOffset) != partialCrc) {
        ++stats.crcFailures;
        return;
    }
    const uint8_t kind = bytes[1];
    const uint8_t count = bytes[SsbWire::CountOffset];
    const uint16_t sequence = SsbWire::readU16(bytes + 2);
    const bool active = state == SsbWire::Buffering || state == SsbWire::Playing;
    if (kind == SsbWire::Start) {
        if (!rfReady || active || sequence || count || bytes[8] > 1 || bytes[9] > 191 ||
            bytes[10] != SsbWire::AudioProfile) return;
        session = id;
        accepted = sequence;
        lowerSideband = bytes[8] != 0;
        power = bytes[9];
        head = tail = 0;
        ending = false;
        trimQ16 = quantizeTrim(SsbWire::readI32(bytes + 4));
        stats = {};
        state = SsbWire::Buffering;
        publishStatus();
        return;
    }
    if (id != session || !active) return;
    if (kind == SsbWire::Abort && count == 0) {
        accepted = sequence;
        complete(SsbWire::Fault);
        return;
    }
    if (sequence != uint16_t(accepted + 1u) || ending) return;
    if (kind == SsbWire::End && count == 0) {
        ending = true;
    } else if (kind == SsbWire::Audio && count > 0 && count <= SsbWire::SamplesPerPacket &&
               count <= QueueSize - (head - tail)) {
        // Publishing head only after checking each sample makes retries atomic.
        for (unsigned n = 0; n < count; ++n) {
            const uint32_t sample = frame[2 + n];
            const uint16_t amplitude = uint16_t(sample);
            if (amplitude > MaxAttenuation && amplitude != Silence) return;
            queue[(head + n) & QueueMask] = {amplitude, int16_t(sample >> 16)};
        }
        head += count;
    } else {
        return;
    }
    trimQ16 = quantizeTrim(SsbWire::readI32(bytes + 4));
    accepted = sequence;
    publishStatus();
}

inline __attribute__((always_inline)) void validatePlayingFrame() {
    const uint32_t header = frame[0];
    const uint32_t footer = frame[FrameWords - 1];
    framePhase = FramePhase::Read;
    if (uint8_t(header) != SsbWire::Magic || uint16_t(footer >> 16) != partialCrc ||
        !uint8_t(footer >> 8)) {
        ++stats.crcFailures;
        return;
    }
    if (uint8_t(footer >> 8) != session) return;
    const uint8_t kind = uint8_t(header >> 8);
    const uint8_t count = uint8_t(footer);
    const uint16_t sequence = uint16_t(header >> 16);
    if (kind == SsbWire::Abort && count == 0) {
        accepted = sequence;
        complete(SsbWire::Fault);
        return;
    }
    if (sequence != uint16_t(accepted + 1u) || ending) return;
    pendingSamples = count;
    if (kind == SsbWire::End && count == 0) {
        framePhase = FramePhase::Trim;
    } else if (kind == SsbWire::Audio && count != 0 && count <= SsbWire::SamplesPerPacket &&
               count <= QueueSize - (head - tail)) {
        copiedSamples = 0;
        framePhase = FramePhase::Copy;
    }
}

// Keep MMIO, checksum work, and queue publication in separate steps.
void IRAM_ATTR __attribute__((optimize("O2"))) pollSpi() {
    switch (framePhase) {
        case FramePhase::Read: {
            const uint32_t status = SPI1S;
            if (status & SPISWBIS) {
                ++stats.spiFrames;
                partialCrc = 0xffff;
                frameWord = 0;
                framePhase = FramePhase::ReadWord;
            } else if (status & OtherSpiDone) {
                // Clear status traffic before a later write can arrive.
                rearmSpi();
            }
            return;
        }
        case FramePhase::ReadWord:
            frame[frameWord] = SPI1W(frameWord);
            ++frameWord;
            if (frameWord < FrameWords) {
                frame[frameWord] = SPI1W(frameWord);
                ++frameWord;
            }
            if (frameWord == FrameWords) {
                framePhase = FramePhase::Rearm;
            }
            return;
        case FramePhase::Checksum: {
            const auto *bytes = reinterpret_cast<const uint8_t *>(&frame[frameWord]);
            uint16_t crc = partialCrc;
            crc = (crc << 8) ^ crcTable.value[(crc >> 8) ^ bytes[0]];
            crc = (crc << 8) ^ crcTable.value[(crc >> 8) ^ bytes[1]];
            if (++frameWord < FrameWords) {
                crc = (crc << 8) ^ crcTable.value[(crc >> 8) ^ bytes[2]];
                crc = (crc << 8) ^ crcTable.value[(crc >> 8) ^ bytes[3]];
            } else {
                framePhase = FramePhase::Validate;
            }
            partialCrc = crc;
            return;
        }
        case FramePhase::Rearm:
            // Keep the reset pulse inside this SPI service step.
            rearmSpi();
            frameWord = 0;
            framePhase = FramePhase::Checksum;
            return;
        case FramePhase::Validate:
            if (state == SsbWire::Playing) {
                validatePlayingFrame();
            } else {
                framePhase = FramePhase::Read;
                processFrame();
            }
            return;
        case FramePhase::Copy: {
            for (unsigned i = 0; i < 2 && copiedSamples < pendingSamples; ++i) {
                const uint32_t sample = frame[2 + copiedSamples];
                const uint16_t amplitude = uint16_t(sample);
                if (amplitude > MaxAttenuation && amplitude != Silence) {
                    framePhase = FramePhase::Read;
                    return;
                }
                queue[(head + copiedSamples) & QueueMask] = {amplitude, int16_t(sample >> 16)};
                ++copiedSamples;
            }
            if (copiedSamples == pendingSamples) framePhase = FramePhase::Trim;
            return;
        }
        case FramePhase::Trim:
            trimQ16 = quantizeTrim(static_cast<int32_t>(frame[1]));
            framePhase = FramePhase::Commit;
            return;
        case FramePhase::Commit:
            head += pendingSamples;
            if (!pendingSamples) ending = true;
            accepted = uint16_t(frame[0] >> 16);
            framePhase = FramePhase::Ack;
            return;
        case FramePhase::Ack:
            publishStatus();
            framePhase = FramePhase::Read;
            return;
    }
}

// Without RF deadlines, snapshot the whole frame and rearm the slave
// before returning to the Arduino loop or inspecting the payload.
void IRAM_ATTR pollBufferedSpi() {
    const uint32_t status = SPI1S;
    if (!(status & SPISWBIS)) {
        if (status & OtherSpiDone) rearmSpi();
        return;
    }
    for (unsigned index = 0; index < FrameWords; ++index) {
        frame[index] = SPI1W(index);
    }
    rearmSpi();
    partialCrc = SsbWire::crc16(reinterpret_cast<const uint8_t *>(frame),
                               SsbWire::ChecksumOffset);
    processFrame();
}

void IRAM_ATTR fillQueue() {
    const uint32_t start = cycles();
    const uint32_t previous = xt_rsil(15);
    // Arduino idle callbacks can leave the SPI slave unserviced between
    // two frames. During prefill, wait on SPI with the RF output gated.
    while (state == SsbWire::Buffering && !ending && head - tail < PrefillSamples &&
           cycles() - start < PrefillTimeout * CpuMHz * 1000) {
        pollBufferedSpi();
    }
    xt_wsr_ps(previous);
}

inline __attribute__((always_inline)) void waitUntil(uint32_t deadline) {
    while (int32_t(deadline - cycles()) > 0) {}
}

inline __attribute__((always_inline)) void integratePhase(PolarModulator &mod,
                                                         int32_t target, uint32_t now) {
    const uint32_t elapsed = now - mod.lastToneCycle;
    const int32_t dt = elapsed > 8192u ? 8192 : int32_t(elapsed);
    const int32_t error = mod.phaseError + (target - mod.activeCode * QuantizerUnit) * dt;
    mod.phaseError = error > PhaseLimit ? PhaseLimit : (error < -PhaseLimit ? -PhaseLimit : error);
    mod.lastToneCycle = now;
}

inline __attribute__((always_inline)) void writeTone(PolarModulator &mod, int32_t target,
                                                   int32_t code, uint32_t bits) {
    writePolarTone(bits | (uint32_t(code) & CodeMask));
    integratePhase(mod, target, cycles());
    mod.activeCode = code;
}

inline __attribute__((always_inline)) uint32_t amplitudeBits(PolarModulator &mod,
                                                           uint16_t attenuation) {
    const uint32_t accumulated = uint32_t(attenuation) + mod.askError;
    mod.askError = uint16_t(accumulated & 255u);
    const uint8_t ask = uint8_t(accumulated >> 8);
    return tonePrefix | Gate | (uint32_t(uint8_t(0u - ask)) << ScaleShift);
}

// SSBTestv1 B2 integrates the tuning error in cycle time. A short pulse at
// the neighboring tuning word cancels it, then the nearest word holds.
unsigned IRAM_ATTR __attribute__((noinline, optimize("O2")))
emitPolar(PolarModulator &mod, uint16_t attenuation, int32_t target, uint32_t sampleAt,
          uint32_t burstEnd) {
    if (attenuation == Silence) {
        gateOff();
        mod.phaseActive = false;
        return 2;
    }
    const uint32_t backedOff = uint32_t(attenuation) + DualAskBackoffQ8;
    attenuation = uint16_t(backedOff > MaxAttenuation ? MaxAttenuation : backedOff);
    const int32_t nearest = (target + QuantizerUnit / 2) >> 16;
    const uint32_t start = cycles();
    if (mod.phaseActive) {
        const uint32_t boundary = int32_t(sampleAt - start) > 0 ? start : sampleAt;
        if (int32_t(boundary - mod.lastToneCycle) > 0) {
            integratePhase(mod, mod.previousTarget, boundary);
        }
        integratePhase(mod, target, start);
    } else {
        mod.phaseError = 0;
        mod.askError = 0;
        mod.lastToneCycle = start;
        mod.activeCode = nearest;
        mod.phaseActive = true;
    }
    mod.previousTarget = target;

    unsigned writes = 0;
    do {
        const uint32_t bits = amplitudeBits(mod, attenuation);
        const uint32_t now = cycles();
        integratePhase(mod, target, now);
        const int32_t budget = int32_t(burstEnd - now) - ToneWriteGuardCycles;
        if (budget > MinPulseBudgetCycles &&
            (mod.phaseError > PhaseThreshold || mod.phaseError < -PhaseThreshold)) {
            const int32_t direction = mod.phaseError > 0 ? 1 : -1;
            const int32_t correction = nearest + direction;
            const int32_t slope = direction * (correction * QuantizerUnit - target);
            const int32_t hold = direction * mod.phaseError / slope;
            const uint32_t holdCycles = uint32_t(hold > budget ? budget : hold);
            writeTone(mod, target, correction, bits);
            waitUntil(mod.lastToneCycle + holdCycles);
            ++writes;
        }
        writeTone(mod, target, nearest, bits);
        ++writes;
    } while (int32_t(burstEnd - cycles()) > ToneWriteGuardCycles);

    return 2 * writes;
}

void IRAM_ATTR serviceSpiTail(uint32_t deadline) {
    const int32_t slack = int32_t(deadline - cycles());
    if (slack > stats.peakSpiSlack) stats.peakSpiSlack = slack;
    if (slack < SpiStepGuardCycles) {
        ++stats.spiDeferred;
        return;
    }
    while (state == SsbWire::Playing && int32_t(deadline - cycles()) >= SpiStepGuardCycles) {
        ++stats.spiSteps;
        pollSpi();
    }
}

void IRAM_ATTR __attribute__((noinline, optimize("O2"))) play() {
    uint32_t sampleAt = cycles() + SampleCycles;
    uint32_t sampleFraction = SampleCycleRemainder;
    int32_t activeTrim = trimQ16;
    PolarModulator mod{};
    serviceSpiTail(sampleAt);

    while (state == SsbWire::Playing) {
        if (tail == head) {
            waitUntil(sampleAt);
            if (!ending) {
                ++stats.underruns;
                complete(SsbWire::Fault);
            } else {
                complete(SsbWire::Done);
            }
            return;
        }

        const PolarSample sample = queue[tail & QueueMask];
        const int32_t difference = trimQ16 - activeTrim;
        // Vary frequency smoothly without resetting the RF phase state.
        activeTrim += difference > 2 ? 2 : (difference < -2 ? -2 : difference);
        const int32_t delta = lowerSideband ? -int32_t(sample.phaseIncrement) : sample.phaseIncrement;
        const int32_t target = CarrierQ16 + activeTrim + delta;

        uint32_t nextSampleAt = sampleAt + SampleCycles;
        sampleFraction += SampleCycleRemainder;
        if (sampleFraction >= SampleRate) {
            sampleFraction -= SampleRate;
            ++nextSampleAt;
        }
        const uint32_t burstEnd = nextSampleAt - SpiTailCycles;
        waitUntil(sampleAt);
        const uint32_t now = cycles();
        const uint32_t late = now - sampleAt;
        if (late > stats.peakLate) stats.peakLate = late;
        if (int32_t(burstEnd - now) <= ToneWriteGuardCycles) {
            ++stats.deadlines;
            complete(SsbWire::Fault);
            return;
        }
        ++tail;
        stats.toneWrites += emitPolar(mod, sample.attenuation, target, sampleAt, burstEnd);
        if ((++stats.samples & 15u) == 0) {
            writeReg(WatchdogFeed, 0x73u);
            publishStatus();
        }
        serviceSpiTail(nextSampleAt);
        sampleAt = nextSampleAt;
    }
}

void startPlayback() {
    setAnalogueScale(power);
    writePolarTone(tonePrefix | (CarrierQ16 >> 16));
    setTxClock(1);
    ESP.wdtDisable();
    const uint32_t ps = xt_rsil(15);
    const uint32_t interrupts = readReg(MacInterruptEnable);
    writeReg(MacInterruptEnable, 0);
    barrier();
    state = SsbWire::Playing;
    publishStatus();
    play();
    gateOff();
    writeReg(MacInterruptEnable, interrupts);
    barrier();
    xt_wsr_ps(ps);
    setTxClock(0);
    ESP.wdtEnable(0);
}

} // namespace

void setup() {
    Serial.begin(115200);
    Serial.setDebugOutput(false);
    rfReady = ESP.getCpuFreqMHz() == CpuMHz && prepareRf();
    state = rfReady ? SsbWire::Idle : SsbWire::Fault;
    configureSpi();
    Serial.println(rfReady ? F("SSB HQ radio 36000 B2 polar dual NCO ready; RF off") : F("SSB HQ radio init failed"));
}

void poll() {
    pollBufferedSpi();
    if (state == SsbWire::Buffering) fillQueue();
    if (state == SsbWire::Buffering) {
        const uint32_t pending = head - tail;
        if (pending >= PrefillSamples || (pending && ending)) {
            startPlayback();
        } else if (ending) {
            complete(SsbWire::Done);
        } else {
            complete(SsbWire::Fault);
        }
    }
    if (reportPending) {
        reportPending = false;
        Serial.printf("SSB HQ state=%u samples=%lu writes=%lu late=%lu missed=%lu underrun=%lu crc=%lu clipped=0 steps=%u deferred=%u spi_frames=%u spi_phase=%u slack=%ld\r\n",
                      unsigned(state), static_cast<unsigned long>(stats.samples),
                      static_cast<unsigned long>(stats.toneWrites), static_cast<unsigned long>(stats.peakLate),
                      static_cast<unsigned long>(stats.deadlines), static_cast<unsigned long>(stats.underruns),
                      static_cast<unsigned long>(stats.crcFailures),
                      stats.spiSteps, stats.spiDeferred, stats.spiFrames, stats.lastSpiPhase,
                      static_cast<long>(stats.peakSpiSlack));
    }
    yield();
}

} // namespace SsbRadio
