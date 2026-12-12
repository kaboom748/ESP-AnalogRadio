#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <stdarg.h>
#include <utility>

extern "C" {
#include <ets_sys.h>
#include <user_interface.h>
}

#include "platform/platform.h"
#include "raw_capture.h"

void pollModulator();

namespace {

constexpr uint32_t DiagnosticBaud = 115200u;
constexpr uint32_t UartConfig = 0x60000020u;
constexpr uint32_t UartStatus = 0x6000001cu;
constexpr uint32_t ResetUartTx = 1u << 18;
constexpr uint32_t UsbTxPin = 1u;
constexpr uint32_t SpiSlaveMode = SPISE | SPISBE;
constexpr uint32_t SpiStatusMagic = 0x53500000u;
constexpr uint32_t SpiOtherDone = SPISRSIS | SPISWSIS | SPISRBIS | SPISTRIS;

constexpr int32_t LoOffsetHz = -312500 + 45000;
constexpr int32_t Nt3CenterK = 3;
constexpr int32_t Nt3MaxK = 7;
constexpr int32_t BoostedKStepHz = 156250;
constexpr int32_t QuantizerUnit = 1 << 16;
constexpr unsigned StereoZero17Hz = 45412u;
constexpr unsigned StereoZero18Hz = 45612u;
constexpr unsigned StereoZero19Hz = 45389u;
constexpr uint32_t MinCarrierHz = 2401000000u;
constexpr uint32_t MaxCarrierHz = 2482500000u;
constexpr uint32_t MpxRate = 120000u;
constexpr uint32_t PlaybackCpuKHz = 320000u;
constexpr uint32_t SamplesPerPacket = 14u;
constexpr uint32_t PrefillSamples = 384u;
constexpr uint32_t QueueSize = 2048u;
constexpr uint8_t BlockMarker = 0xc3u;
constexpr uint8_t FinalFlag = 0x80u;
constexpr uint8_t CountMask = 0x0fu;
constexpr unsigned PacketWords = 8u;
constexpr unsigned CommitWord = PacketWords + 1u;
constexpr unsigned ResetWord = CommitWord + 1u;
constexpr unsigned ClearWord = ResetWord + 1u;
constexpr unsigned AckWord = ClearWord + 1u;
constexpr unsigned StatusResetWord = AckWord + 1u;
constexpr unsigned StatusClearWord = StatusResetWord + 1u;
static_assert(PacketWords * sizeof(uint32_t) == 4u + SamplesPerPacket * sizeof(int16_t));
constexpr uint8_t StartPrefix[] = {0xa7u, 0x5au, 0x91u};
constexpr uint8_t StartLength = 10u;
constexpr uint8_t FirstStartVersion = 2u;
constexpr uint8_t CellsByStartVersion[] = {17u, 13u, 14u, 15u, 16u, 0u, 18u, 19u};
constexpr uint8_t PacedStartFlag = 0x80u;
constexpr uint8_t DampedStartFlag = 0x40u;

enum class End : uint8_t { Complete, PrefillTimeout, Underflow, LinkFault, Deadline, RfFault };
enum class LinkState : uint8_t { Idle, Active, Done, Failed };
enum class LinkError : uint8_t { None, Start, Header, Sequence, Overflow, Padding, Checksum };

struct Decoder {
    int16_t queue[QueueSize];
    uint32_t head, tail, packets;
    uint32_t word, checksum;
    uint32_t header, raw, statusReads;
    unsigned wordIndex;
    uint8_t sequence, samples;
    bool packetFinal, final;
    LinkError error;
};

struct StartRequest {
    uint32_t carrierHz;
    uint8_t apwr;
    uint8_t cells;
    bool paced;
    bool damped;
};

struct Stats {
    End reason;
    uint32_t frames, cells, edges, late, peakLate;
    unsigned missedSlot, clipped;
};

LivePlatform::Clock linkClock;
Decoder wire;
uint8_t startPacket[StartLength];
bool clockReady = false;

inline __attribute__((always_inline)) void publishStatus(LinkState state) {
    SPI1WS = SpiStatusMagic | (uint32_t(state) << 8) | wire.sequence;
}

inline __attribute__((always_inline)) void rearmSlave() {
    SPI1S = SpiSlaveMode | SPISSRES;
    SPI1S = SpiSlaveMode;
}

inline __attribute__((always_inline)) void rearmStatusOnly() {
    const uint32_t raw = SPI1S;
    if (!(raw & SPISWBIS) && (raw & SpiOtherDone)) rearmSlave();
}

LIVE_IRAM_SECTION("configureSpiSlave") __attribute__((noinline)) void configureSpiSlave() {
    // Use the Arduino SPISlave register format with the IRQ enables cleared.
    // 0x02 + 8-bit address + 32 bytes writes W0..W7; 0x04 reads SPI1WS.
    SPI1S = SpiSlaveMode | SPISSRES;
    SPI1U = SPIUMISOH | SPIUCOMMAND | SPIUSSE;
    SPI1CLK = 0;
    SPI1U2 = 7u << SPILCOMMAND;
    SPI1S1 = (31u << SPIS1LSTA) | (255u << SPIS1LBUF) |
             (7u << SPIS1LWBA) | (7u << SPIS1LRBA) | SPIS1RSTA;
    SPI1P = 1u << 19;
    SPI1C2 = (2u << SPIC2MOSIDN_S) | (1u << SPIC2MISODM_S);
    SPI1CMD = SPIBUSY;
    SPI1S = SpiSlaveMode;
    publishStatus(LinkState::Idle);
}

inline __attribute__((always_inline)) uint8_t startChecksum() {
    uint8_t crc = 0;
    for (uint8_t i = 0; i < StartLength - 1u; ++i) {
        crc ^= startPacket[i];
        for (uint8_t bit = 0; bit < 8; ++bit) crc = uint8_t((crc << 1) ^ ((crc & 128u) ? 7u : 0u));
    }
    return crc;
}

LIVE_IRAM_SECTION("readPdmStart") __attribute__((noinline)) bool readStart(StartRequest &request) {
    bool padded = true;
    for (unsigned index = 0; index < PacketWords; ++index) {
        const uint32_t word = SPI1W(index);
        for (unsigned byte = 0; byte < sizeof(word); ++byte) {
            const unsigned offset = index * sizeof(word) + byte;
            const uint8_t value = uint8_t(word >> (8u * byte));
            if (offset < StartLength) startPacket[offset] = value;
            else if (value) padded = false;
        }
    }
    rearmSlave();
    if (!padded) return false;
    for (unsigned index = 0; index < sizeof(StartPrefix); ++index) {
        if (startPacket[index] != StartPrefix[index]) return false;
    }
    if (startChecksum() != startPacket[StartLength - 1u]) return false;
    const uint8_t version = startPacket[3] & ~(PacedStartFlag | DampedStartFlag);
    if (version < FirstStartVersion || version - FirstStartVersion >= sizeof(CellsByStartVersion)) return false;
    request.carrierHz = uint32_t(startPacket[4]) | (uint32_t(startPacket[5]) << 8) |
                        (uint32_t(startPacket[6]) << 16) | (uint32_t(startPacket[7]) << 24);
    request.apwr = startPacket[8];
    request.cells = CellsByStartVersion[version - FirstStartVersion];
    request.paced = (startPacket[3] & PacedStartFlag) != 0u;
    request.damped = (startPacket[3] & DampedStartFlag) != 0u;
    // This permanent-clock image reserves IRAM for the selected WEMOv2
    // PDM18 implementation and its RAW receiver.
    if (request.cells != 18u || !request.damped) return false;
    return request.carrierHz >= MinCarrierHz && request.carrierHz <= MaxCarrierHz && request.apwr <= 191u;
}

inline __attribute__((always_inline)) uint32_t available() {
    return wire.head - wire.tail;
}

inline __attribute__((always_inline)) bool linkError(LinkError error) {
    wire.error = error;
    return false;
}

inline __attribute__((always_inline)) void pollDataReady() {
    if (!wire.wordIndex) {
        const uint32_t raw = SPI1S;
        if (!wire.final && (raw & SPISWBIS)) {
            wire.raw = raw;
            wire.wordIndex = 1u;
        } else if (raw & (SpiOtherDone | SPISWBIS)) {
            wire.wordIndex = StatusResetWord;
        }
    }
}

inline __attribute__((always_inline)) void readDataWord() {
    const unsigned index = wire.wordIndex;
    if (index - 1u < PacketWords) wire.word = SPI1W(index - 1u);
}

inline __attribute__((always_inline)) bool addToChecksum() {
    const unsigned index = wire.wordIndex;
    const uint32_t word = wire.word;
    if (index == 1u) {
        wire.header = word;
        const uint8_t control = uint8_t(word >> 16);
        const unsigned count = control & CountMask;
        // Only FINAL may carry zero samples. The unsigned range check
        // keeps ordinary data headers on the same fast path.
        if (uint8_t(word) != BlockMarker || (control & ~(FinalFlag | CountMask)) ||
            (count - 1u >= SamplesPerPacket && control != FinalFlag)) return linkError(LinkError::Header);
        if (uint8_t(word >> 8) != wire.sequence) return linkError(LinkError::Sequence);
        if (count > QueueSize - available()) return linkError(LinkError::Overflow);
        wire.samples = count;
        wire.packetFinal = (control & FinalFlag) != 0u;
        wire.checksum = word;
    } else if (index - 2u < PacketWords - 1u) {
        wire.checksum ^= word;
    }
    return true;
}

inline __attribute__((always_inline)) bool stageDataWord() {
    const unsigned index = wire.wordIndex;
    if (index - 1u >= PacketWords) return true;
    if (index > 1u) {
        const unsigned sample = (index - 2u) * 2u;
        const uint32_t word = wire.word;
        if (sample < wire.samples) {
            wire.queue[(wire.head + sample) & (QueueSize - 1u)] = int16_t(word);
            if (sample + 1u < wire.samples) {
                wire.queue[(wire.head + sample + 1u) & (QueueSize - 1u)] = int16_t(word >> 16);
            } else if (word >> 16) {
                return linkError(LinkError::Padding);
            }
        } else if (word) {
            return linkError(LinkError::Padding);
        }
    }
    wire.wordIndex = index + 1u;
    return true;
}

inline __attribute__((always_inline)) bool commitPacket() {
    if (wire.wordIndex == CommitWord) {
        uint32_t checksum = wire.checksum;
        checksum ^= checksum >> 16;
        checksum ^= checksum >> 8;
        if (uint8_t(checksum)) return linkError(LinkError::Checksum);
        wire.head += wire.samples;
        ++wire.sequence;
        ++wire.packets;
        wire.final = wire.packetFinal;
        wire.wordIndex = ResetWord;
    }
    return true;
}

inline __attribute__((always_inline)) void resetDone() {
    const unsigned index = wire.wordIndex;
    if (index == ResetWord || index == StatusResetWord) {
        // Match Arduino SPISlave's sync-reset then raw-clear order before ACK.
        SPI1S = SpiSlaveMode | SPISSRES;
        wire.wordIndex = index + 1u;
    }
}

inline __attribute__((always_inline)) void clearDone() {
    const unsigned index = wire.wordIndex;
    if (index == ClearWord || index == StatusClearWord) {
        SPI1S = SpiSlaveMode;
        if (index == ClearWord) {
            wire.wordIndex = AckWord;
        } else {
            ++wire.statusReads;
            wire.wordIndex = 0;
        }
    }
}

inline __attribute__((always_inline)) void acknowledgePacket() {
    if (wire.wordIndex == AckWord) {
        publishStatus(LinkState::Active);
        wire.wordIndex = 0u;
    }
}

inline __attribute__((always_inline)) bool serviceLink(unsigned slot) {
    // Each slot does at most one peripheral access. Two words per MPX sample
    // leaves time for the master to read the ACK before streaming its next block.
    switch (slot) {
        case 0u: pollDataReady(); break;
        case 1u:
        case 4u: readDataWord(); break;
        case 2u:
        case 5u: return addToChecksum();
        case 3u:
        case 6u: return stageDataWord();
        case 7u: return commitPacket();
        case 8u: resetDone(); break;
        case 9u: clearDone(); break;
        case 10u: acknowledgePacket(); break;
        default: break;
    }
    return true;
}

LIVE_IRAM_SECTION("linkPrefill") End prefill() {
    const uint32_t limit = linkClock.cpuKHz * 2500u;
    const uint32_t start = LivePlatform::cycles();
    while (available() < PrefillSamples && !wire.final) {
        if (LivePlatform::cycles() - start >= limit) return End::PrefillTimeout;
        pollDataReady();
        if (wire.wordIndex == 1u) {
            for (unsigned index = 0; index < PacketWords; ++index) {
                readDataWord();
                if (!addToChecksum() || !stageDataWord()) return End::LinkFault;
            }
            if (!commitPacket()) return End::LinkFault;
        }
        resetDone();
        clearDone();
        acknowledgePacket();
        LivePlatform::feed();
    }
    return End::Complete;
}

inline __attribute__((always_inline)) uint32_t waitEdge(uint32_t deadline, uint32_t period,
                                                        uint32_t first, uint32_t second,
                                                        bool changed) {
    uint32_t late;
    asm volatile(
        "1: rsr.ccount %[late]\n\t"
        "sub %[late],%[late],%[deadline]\n\t"
        "bltz %[late],1b\n\t"
        "bgeu %[late],%[period],2f\n\t"
        "beqz %[changed],2f\n\t"
        "s32i %[first],%[tone],0\n\t"
        "s32i %[second],%[tone],4\n\t"
        "memw\n"
        "2:"
        : [late] "=&a"(late)
        : [deadline] "a"(deadline), [period] "a"(period), [changed] "a"(changed),
          [first] "a"(first), [second] "a"(second), [tone] "a"(LivePlatform::Tone1)
        : "memory");
    return late;
}

inline __attribute__((always_inline)) uint32_t waitMeasuredEdge(uint32_t deadline, uint32_t period,
                                                        uint32_t first, uint32_t second,
                                                        int32_t jump) {
    uint32_t late;
    asm volatile(
        "1: rsr.ccount %[late]\n\t"
        "sub %[late],%[late],%[deadline]\n\t"
        "bltz %[late],1b\n\t"
        "bgeu %[late],%[period],2f\n\t"
        "beqz %[jump],2f\n\t"
        "s32i %[first],%[tone],0\n\t"
        "s32i %[second],%[tone],4\n\t"
        "memw\n\t"
        "rsr.ccount %[late]\n\t"
        "sub %[late],%[late],%[deadline]\n"
        "2:"
        : [late] "=&a"(late)
        : [deadline] "a"(deadline), [period] "a"(period), [jump] "a"(jump),
          [first] "a"(first), [second] "a"(second), [tone] "a"(LivePlatform::Tone1)
        : "memory");
    return late;
}

template<unsigned Cells, bool Damped = false>
inline __attribute__((always_inline)) void playMpx(Stats &stats) {
    constexpr bool roundPrediction = Damped && Cells >= 17u;
    constexpr unsigned watchdogSlot = Cells >= 17u ? 14u : 11u;
    constexpr unsigned clockTrimSlot = Cells >= 17u ? 15u : 12u;
    constexpr uint32_t cellRateKHz = MpxRate * Cells / 1000u;
    constexpr uint32_t correctionQ16 = (cellRateKHz * 65536u + PlaybackCpuKHz / 2u) / PlaybackCpuKHz;
    constexpr uint32_t nominalPeriodQ16 = (uint64_t(PlaybackCpuKHz) * 65536u + cellRateKHz / 2u) / cellRateKHz;
    uint32_t periodQ16 = nominalPeriodQ16;
    const uint32_t baseA = (LivePlatform::read32(LivePlatform::Tone1) & ~LivePlatform::ToneKMask) |
                           LivePlatform::ToneGate;
    const uint32_t baseB = (LivePlatform::read32(LivePlatform::Tone2) & ~LivePlatform::ToneKMask) |
                           LivePlatform::ToneGate;
    const int32_t targetDepth = int32_t(available()) - int32_t(SamplesPerPacket / 2u);
    int32_t depthErrorQ4 = 0;
    int32_t periodIntegral = 0;
    uint32_t accumulator1 = 0, accumulator2 = 0, previousCarry = 0;
    int32_t pole1 = 0, pole2 = 0, pole3 = 0;
    uint32_t lastCode = UINT32_MAX;
    int32_t edgeCorrection = 0;
    uint32_t phase = 0;
    uint32_t deadline = LivePlatform::cycles() + 4096u;

    for (;;) {
        if (!available()) {
            stats.reason = wire.final ? End::Complete : End::Underflow;
            stats.cells = stats.frames * Cells;
            if (wire.final) {
                while (int32_t(LivePlatform::cycles() - deadline) < 0) {}
            }
            return;
        }
        const int32_t sample = wire.queue[wire.tail++ & (QueueSize - 1u)];
        const int32_t demand = (sample * 24576 + 16384) >> 15;
        const uint32_t step = uint32_t(4 + (demand >> 16));
        const uint32_t demandFraction = uint32_t(demand) & 65535u;
        const int32_t biasedDemand = Nt3CenterK * QuantizerUnit + demand;
        const int32_t roundedDemand = biasedDemand + QuantizerUnit / 2;
        for (unsigned slot = 0; slot < Cells; ++slot) {
            phase += periodQ16;
            const uint32_t period = phase >> 16;
            phase &= 65535u;
            uint32_t code;
            if constexpr (Damped) {
                // beta * (H-H^3) moves two zeros to cos(w) = 1 - beta/4.
                // The half-pole stays fixed, and beta preserves the notch in hertz.
                int32_t feedback = 3 * (pole2 - pole1) - pole3;
                if constexpr (Cells == 17u) feedback += (5 * (pole1 - pole3)) >> 7;
                else if constexpr (Cells == 18u) feedback += (9 * (pole1 - pole3)) >> 8;
                else if constexpr (Cells == 19u) feedback += (pole1 - pole3) >> 5;
                const int32_t prediction = (roundPrediction ? roundedDemand : biasedDemand) + edgeCorrection + feedback;
                int32_t quantized = (prediction + (roundPrediction ? 0 : QuantizerUnit / 2)) >> 16;
                int32_t error;
                if (__builtin_expect(uint32_t(quantized) > uint32_t(Nt3MaxK), false)) {
                    ++stats.clipped;
                    if (quantized < 0) {
                        quantized = 0;
                        error = QuantizerUnit / 2;
                    } else {
                        quantized = Nt3MaxK;
                        error = -QuantizerUnit / 2;
                    }
                } else {
                    // The rounded prediction's remainder gives the same signed error.
                    if constexpr (roundPrediction) error = QuantizerUnit / 2 - (prediction & (QuantizerUnit - 1));
                    else error = quantized * QuantizerUnit - prediction;
                }
                pole3 = (pole3 + pole2) >> 1;
                pole2 = (pole2 + pole1) >> 1;
                pole1 = (pole1 + error) >> 1;
                code = uint32_t(quantized);
            } else {
                const int32_t first = int32_t(accumulator1 + demandFraction) + edgeCorrection;
                accumulator1 = uint32_t(first) & 65535u;
                const uint32_t second = accumulator2 + accumulator1;
                accumulator2 = second & 65535u;
                const uint32_t carry = second >> 16;
                const uint32_t shaped = (step + (first >> 16) + carry - previousCarry) & 7u;
                code = shaped >= 2u ? shaped - 2u : 0u;
                previousCarry = carry;
            }

            const bool changed = code != lastCode;
            const uint32_t late = waitEdge(deadline, period, baseA | code, baseB | code, changed);
            if (late >= period) {
                stats.reason = End::Deadline;
                if (late > stats.peakLate) stats.peakLate = late;
                stats.missedSlot = slot + 1u;
                stats.cells = stats.frames * Cells + slot;
                return;
            }
            edgeCorrection = 0;
            if (changed) {
                if (lastCode != UINT32_MAX) {
                    edgeCorrection = (int32_t(code) - int32_t(lastCode)) * int32_t(late) * correctionQ16;
                }
                lastCode = code;
                ++stats.edges;
                if (late > stats.peakLate) stats.peakLate = late;
                if (late * 3u > period) ++stats.late;
            }
            deadline += period;
            if (__builtin_expect(!serviceLink(slot), false)) {
                stats.reason = End::LinkFault;
                stats.cells = stats.frames * Cells + slot + 1u;
                return;
            }
            if (slot == watchdogSlot && (stats.frames & 255u) == 0u) {
                LivePlatform::feed();
            } else if (slot == clockTrimSlot && (stats.frames & 255u) == 128u && !wire.final) {
                // Average the packet ripple before trimming the playback clock.
                const int32_t error = (targetDepth - int32_t(available())) * 16;
                depthErrorQ4 += (error - depthErrorQ4) >> 3;
                periodIntegral += depthErrorQ4 / 32;
                if (periodIntegral > 8192) periodIntegral = 8192;
                if (periodIntegral < -8192) periodIntegral = -8192;
                int32_t trim = 2 * depthErrorQ4 + periodIntegral;
                if (trim > 12288) trim = 12288;
                if (trim < -12288) trim = -12288;
                periodQ16 = uint32_t(int32_t(nominalPeriodQ16) + trim);
            }
        }
        ++stats.frames;
    }
}

LIVE_IRAM_SECTION("pdm13Mpx") __attribute__((noinline, optimize("O2")))
void play13(Stats &stats) { playMpx<13>(stats); }

LIVE_IRAM_SECTION("pdm14Mpx") __attribute__((noinline, optimize("O2")))
void play14(Stats &stats) { playMpx<14>(stats); }

LIVE_IRAM_SECTION("pdm15Mpx") __attribute__((noinline, optimize("O2")))
void play15(Stats &stats) { playMpx<15>(stats); }

LIVE_IRAM_SECTION("pdm16Mpx") __attribute__((noinline, optimize("O2")))
void play16(Stats &stats) { playMpx<16>(stats); }

LIVE_IRAM_SECTION("pdm17Mpx") __attribute__((noinline, optimize("O2")))
void play17(Stats &stats) { playMpx<17>(stats); }

LIVE_IRAM_SECTION("pdm14Nt3") __attribute__((noinline, optimize("O2")))
void play14Damped(Stats &stats) { playMpx<14, true>(stats); }

LIVE_IRAM_SECTION("pdm17Nt3") __attribute__((noinline, optimize("O2")))
void play17Damped(Stats &stats) { playMpx<17, true>(stats); }

template <typename EmitCell, std::size_t... Slots>
inline __attribute__((always_inline)) bool emitFixedSlots(EmitCell &emit, std::index_sequence<Slots...>) {
    return (emit(std::integral_constant<unsigned, Slots>{}) && ...);
}

LIVE_IRAM_SECTION("pdm18Nt3") __attribute__((noinline, optimize("O2")))
void play18Damped(Stats &stats) {
    constexpr unsigned Cells = 18u;
    constexpr uint32_t cellRateKHz = MpxRate * Cells / 1000u;
    constexpr uint32_t correctionQ16 = (cellRateKHz * 65536u + PlaybackCpuKHz / 2u) / PlaybackCpuKHz;
    constexpr uint32_t nominalPeriodQ16 = (uint64_t(PlaybackCpuKHz) * 65536u + cellRateKHz / 2u) / cellRateKHz;
    constexpr int32_t TrimLimitQ16 = 12288;
    constexpr uint32_t lateThreshold = (nominalPeriodQ16 >> 16) / 3u;
    static_assert(((nominalPeriodQ16 - TrimLimitQ16) >> 16) / 3u == lateThreshold);
    static_assert(((nominalPeriodQ16 + TrimLimitQ16 + 65535u) >> 16) / 3u == lateThreshold);
    const uint32_t baseA = (LivePlatform::read32(LivePlatform::Tone1) & ~LivePlatform::ToneKMask) |
                           LivePlatform::ToneGate;
    const uint32_t baseB = (LivePlatform::read32(LivePlatform::Tone2) & ~LivePlatform::ToneKMask) |
                           LivePlatform::ToneGate;
    const int32_t targetDepth = int32_t(available()) - int32_t(SamplesPerPacket / 2u);
    uint32_t periodQ16 = nominalPeriodQ16;
    int32_t depthErrorQ4 = 0;
    int32_t periodIntegral = 0;
    int32_t pole1 = 0, pole2 = 0, pole3 = 0;
    int32_t lastCode = -1;
    int32_t edgeCorrection = 0;
    uint32_t phase = 0;
    uint32_t deadline = LivePlatform::cycles() + 4096u;

    for (;;) {
        if (!available()) {
            stats.reason = wire.final ? End::Complete : End::Underflow;
            stats.cells = stats.frames * Cells;
            if (wire.final) while (int32_t(LivePlatform::cycles() - deadline) < 0) {}
            return;
        }
        const int32_t sample = wire.queue[wire.tail++ & (QueueSize - 1u)];
        const int32_t demand = (sample * 24576 + 16384) >> 15;
        const int32_t roundedDemand = Nt3CenterK * QuantizerUnit + demand + QuantizerUnit / 2;

        auto emit = [&](auto index) __attribute__((always_inline)) -> bool {
            constexpr unsigned slot = decltype(index)::value;
            phase += periodQ16;
            const uint32_t period = phase >> 16;
            phase &= 65535u;

            // Same half-pole and 9/256 conjugate-zero term as the ordinary PDM18 path.
            const int32_t feedback = 3 * (pole2 - pole1) - pole3 + ((9 * (pole1 - pole3)) >> 8);
            const int32_t prediction = roundedDemand + edgeCorrection + feedback;
            int32_t quantized = prediction >> 16;
            int32_t error = QuantizerUnit / 2 - (prediction & (QuantizerUnit - 1));
            if (__builtin_expect(uint32_t(quantized) > uint32_t(Nt3MaxK), false)) {
                ++stats.clipped;
                if (quantized < 0) {
                    quantized = 0;
                    error = QuantizerUnit / 2;
                } else {
                    quantized = Nt3MaxK;
                    error = -QuantizerUnit / 2;
                }
            }
            pole3 = (pole3 + pole2) >> 1;
            pole2 = (pole2 + pole1) >> 1;
            pole1 = (pole1 + error) >> 1;
            const uint32_t code = uint32_t(quantized);

            const int32_t jump = quantized - lastCode;
            const uint32_t late = waitMeasuredEdge(deadline, period, baseA | code, baseB | code, jump);
            if (__builtin_expect(late >= period, false)) {
                stats.reason = End::Deadline;
                if (late > stats.peakLate) stats.peakLate = late;
                stats.missedSlot = slot + 1u;
                stats.cells = stats.frames * Cells + slot;
                return false;
            }
            edgeCorrection = 0;
            if (jump) {
                if (lastCode >= 0) {
                    const int32_t delayedJump = jump * (int32_t(late) + 24);
                    // Use the hardware multiply for the exact Q16 scale.
                    asm("mull %0,%1,%2" : "=a"(edgeCorrection) : "a"(delayedJump), "a"(correctionQ16));
                }
                lastCode = quantized;
                ++stats.edges;
                if (late > stats.peakLate) stats.peakLate = late;
                if (late > lateThreshold) ++stats.late;
            }
            deadline += period;

            if (__builtin_expect(!serviceLink(slot), false)) {
                stats.reason = End::LinkFault;
                stats.cells = stats.frames * Cells + slot + 1u;
                return false;
            }
            if constexpr (slot == 14u) {
                if ((stats.frames & 255u) == 0u) LivePlatform::feed();
            } else if constexpr (slot == 15u) {
                if ((stats.frames & 255u) == 128u && !wire.final) {
                    const int32_t depthError = (targetDepth - int32_t(available())) * 16;
                    depthErrorQ4 += (depthError - depthErrorQ4) >> 3;
                    periodIntegral += depthErrorQ4 / 32;
                    if (periodIntegral > 8192) periodIntegral = 8192;
                    if (periodIntegral < -8192) periodIntegral = -8192;
                    int32_t trim = 2 * depthErrorQ4 + periodIntegral;
                    if (trim > TrimLimitQ16) trim = TrimLimitQ16;
                    if (trim < -TrimLimitQ16) trim = -TrimLimitQ16;
                    periodQ16 = uint32_t(int32_t(nominalPeriodQ16) + trim);
                }
            }
            return true;
        };
        if (!emitFixedSlots(emit, std::make_index_sequence<Cells>{})) return;
        ++stats.frames;
    }
}

LIVE_IRAM_SECTION("pdm19Nt3") __attribute__((noinline, optimize("O2")))
void play19Damped(Stats &stats) { playMpx<19, true>(stats); }

LIVE_IRAM_SECTION("rearUsbByte") __attribute__((noinline)) void sendUsbByte(char byte) {
    while (!LivePlatform::writeUart(uint8_t(byte))) {
        rearmStatusOnly();
        LivePlatform::feed();
    }
    rearmStatusOnly();
}

LIVE_IRAM_SECTION("rearUsbLog") __attribute__((noinline)) void reportLine(const char *format, ...) {
    va_list args;
    va_start(args, format);
    ets_vprintf(sendUsbByte, format, args);
    va_end(args);
    const uint32_t start = LivePlatform::cycles();
    while ((LivePlatform::read32(UartStatus) >> 16) & 255u) {
        if (LivePlatform::cycles() - start >= 6000000u) return;
        rearmStatusOnly();
        LivePlatform::feed();
    }
    // Wait for the last byte to leave the shift register before a new clock boost.
    const uint32_t lastByte = LivePlatform::cycles();
    const uint32_t characterCycles = (linkClock.cpuKHz * 10000u + DiagnosticBaud - 1u) / DiagnosticBaud;
    while (LivePlatform::cycles() - lastByte < characterCycles) rearmStatusOnly();
}

LIVE_IRAM_SECTION("rearTuneReport") __attribute__((noinline)) void reportTune() {
    const auto &tune = LivePlatform::lastTuneDiagnostics();
    reportLine("RAW80 RF tune_fault=%u lo_hz=%lu base_mhz=%lu offset_q10=%ld xtal=%u lock=%u tries=%u expected_sdm=%06lx actual_sdm=%06lx path=%lx coarse=%lx fine=%lx cal_restarts=%u cal_us=%lu cal_lock=%u warm_tried=%u warm_used=%u vco_seed=%u vco_result=%u restore_lo=%lu restore_sdm=%06lx restore_lock=%u\r\n",
               unsigned(tune.fault), (unsigned long)tune.loHz, (unsigned long)tune.baseMHz,
               (long)tune.offsetQ10, unsigned(tune.crystal), unsigned(tune.locked), unsigned(tune.attempts),
               (unsigned long)tune.expectedSdm, (unsigned long)tune.actualSdm,
               (unsigned long)tune.path, (unsigned long)tune.coarse, (unsigned long)tune.fine,
               unsigned(tune.calibrationRestarts), (unsigned long)tune.calibrationUs,
               unsigned(tune.lockedWhileCalibrating), unsigned(tune.warmTried), unsigned(tune.warmUsed),
               unsigned(tune.vcoSeed), unsigned(tune.vcoResult), (unsigned long)tune.rollbackLoHz,
               (unsigned long)tune.rollbackSdm, unsigned(tune.rollbackLocked));
}

LIVE_IRAM_SECTION("rearTxReport") __attribute__((noinline)) void report(
        const StartRequest &request, uint32_t cpuKHz, const Stats &stats) {
    const char *const reasons[] = {"complete", "prefill", "underflow", "link", "deadline", "rf"};
    unsigned zeroHz = 0;
    if (request.damped) {
        switch (request.cells) {
            case 17u: zeroHz = StereoZero17Hz; break;
            case 18u: zeroHz = StereoZero18Hz; break;
            case 19u: zeroHz = StereoZero19Hz; break;
        }
    }
    reportLine(
             "PDM_MPX pdm=%u end=%s cpu_khz=%lu frames=%lu cells=%lu packets=%lu edges=%lu late=%lu peak_late=%lu missed_slot=%u uart=0 paced=%u ntf=%u clipped=%u pole_q4=%u zero_hz=%u spi=%u next_seq=%u spi_hdr=%08lx spi_raw=%08lx spi_reads=%lu\r\n",
             unsigned(request.cells), reasons[unsigned(stats.reason)], (unsigned long)cpuKHz,
             (unsigned long)stats.frames, (unsigned long)stats.cells, (unsigned long)wire.packets,
             (unsigned long)stats.edges, (unsigned long)stats.late, (unsigned long)stats.peakLate,
             stats.missedSlot, unsigned(request.paced), request.damped ? 3u : 2u, stats.clipped,
             request.damped ? 8u : 0u, zeroHz, unsigned(wire.error), unsigned(wire.sequence),
             (unsigned long)wire.header, (unsigned long)wire.raw, (unsigned long)wire.statusReads);

}

LIVE_IRAM_SECTION("linkSession") __attribute__((noinline)) void runSession(const StartRequest &request) {
    wire.head = wire.tail = wire.packets = 0;
    wire.wordIndex = wire.sequence = 0;
    wire.header = wire.raw = wire.statusReads = 0;
    wire.final = false;
    wire.error = LinkError::None;
    Stats stats{};
    stats.reason = End::RfFault;
    uint32_t runCpu = 0;
    const int32_t centerK = request.damped ? Nt3CenterK : 2;
    const int32_t loOffset = LoOffsetHz - (centerK - 2) * BoostedKStepHz;
    if (LivePlatform::armTx(uint32_t(int32_t(request.carrierHz) + loOffset), request.apwr, 0, uint16_t(centerK))) {
        if (LivePlatform::boost320(linkClock)) {
            runCpu = linkClock.cpuKHz;
            publishStatus(LinkState::Active);
            stats.reason = prefill();
            // Empty FINAL can end prefill without starting the PDM clock.
            if (stats.reason == End::Complete && available()) {
                play18Damped(stats);
            }
            LivePlatform::gateOff();
            LivePlatform::stopTx(linkClock);
        }
    }
    rearmSlave();
    publishStatus(stats.reason == End::Complete ? LinkState::Done : LinkState::Failed);
    report(request, runCpu, stats);
    if (stats.reason == End::RfFault || LivePlatform::lastTuneDiagnostics().warmTried) reportTune();
}

LIVE_IRAM_SECTION("rearRawDispatch") __attribute__((noinline)) void dispatchRaw() {
    RawWire::Command command{};
    if (!RawRear::readCommand(command)) {
        publishStatus(LinkState::Idle);
        return;
    }
    if (command.type == RawWire::Stop) {
        publishStatus(LinkState::Idle);
        return;
    }
    SPI1WS = RawWire::status(RawWire::Starting, command.session, 0);
    RawRear::Stats stats{};
    const RawRear::Result result = RawRear::run(command, linkClock, stats);
    configureSpiSlave();
    if (result != RawRear::Stopped && result != RawRear::LinkIdle) {
        SPI1WS = RawWire::status(RawWire::Rejected, command.session, result);
    }
    reportLine(
             "RAW80 RX end=%u cpu_khz=%lu bursts=%lu invalid=%lu published=%lu read=%lu dropped=%lu max_start_gap=%lu spi_rd=%lu spi_wr=%lu spi_st=%lu done_cs_low=%lu\r\n",
             unsigned(result), (unsigned long)stats.capturedCpuKHz, (unsigned long)stats.bursts,
             (unsigned long)stats.invalid, (unsigned long)stats.published, (unsigned long)stats.read,
             (unsigned long)stats.dropped, (unsigned long)stats.longestGap,
             (unsigned long)stats.spiReads, (unsigned long)stats.spiWrites,
             (unsigned long)stats.spiStatus, (unsigned long)stats.spiCompletedLow);
    if (result == RawRear::Tune || LivePlatform::lastTuneDiagnostics().warmTried) reportTune();
}

}  // namespace

LIVE_IRAM_SECTION("rearPermanentSetup") __attribute__((noinline)) void setupModulator() {
    WiFi.persistent(false);
    wifi_station_set_auto_connect(0);
    WiFi.mode(WIFI_OFF);
    clockReady = LivePlatform::boot160(linkClock);
    if (!clockReady) return;
    pinMode(UsbTxPin, SPECIAL);
    pinMode(SS, SPECIAL);
    pinMode(SCK, SPECIAL);
    pinMode(MISO, SPECIAL);
    pinMode(MOSI, SPECIAL);
    clockReady = LivePlatform::enterPermanent320(linkClock);
    if (!clockReady) {
        reportLine("ERR WEMOV2 REAR_CLOCK320\r\n");
        return;
    }
    configureSpiSlave();
    reportLine("PDM_MPX_READY\r\nOK WEMOV2 REAR\r\nOK REAR320 cpu_khz=%lu bus_khz=%lu\r\n",
               (unsigned long)linkClock.cpuKHz, (unsigned long)linkClock.busKHz);
    for (;;) {
        pollModulator();
        LivePlatform::feed();
    }
}

LIVE_IRAM_SECTION("rearPermanentPoll") __attribute__((noinline)) void pollModulator() {
    if (!clockReady) return;
    const uint32_t raw = SPI1S;
    if (!(raw & SPISWBIS)) {
        if (raw & SpiOtherDone) rearmSlave();
        return;
    }
    if (RawRear::isCommand()) {
        dispatchRaw();
        return;
    }
    StartRequest request{};
    if (readStart(request)) {
        runSession(request);
    } else {
        wire.error = LinkError::Start;
        publishStatus(LinkState::Failed);
    }
}
