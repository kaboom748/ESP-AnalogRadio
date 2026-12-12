#include <Arduino.h>

#include "raw_capture.h"

extern "C" char _data_start, _bss_start;

namespace RawRear {
namespace {

using LivePlatform::barrier;
using LivePlatform::cycles;
using LivePlatform::read32;
using LivePlatform::write32;

constexpr uint32_t Bank0 = 0x3ffe8000u, RawControl = 0x3ff20e20u, RawStatus = 0x3ff20e24u;
constexpr uint32_t Arm = 1u << 31, Done = 1u << 18, Pulse = 1u << 19;
constexpr uint32_t FirstMarker = 0x81c01234u, LastMarker = 0x82c04321u, GuardMarker = 0x9a013ae0u;
constexpr uint32_t SlaveMode = SPISE | SPISBE;
constexpr uint32_t SpiDone = SPISRSIS | SPISRBIS | SPISWBIS;
constexpr uint32_t RearChipSelect = 1u << 15;
constexpr uint32_t RawWords = 2048u, Taps = 16u;
constexpr uint32_t Stride = RawWords / (RawWire::Samples * Taps);
constexpr uint32_t RawCycles = RawWords * 4u;
constexpr uint32_t MinimumBurstInterval = 9600u;
constexpr uint32_t CenterOffset = (Taps - 1u) * Stride * 2u;
constexpr uint32_t IfOffsetHz = 60000u;
constexpr uint32_t FrameQueue = 16u;
static_assert(RawWire::Samples * Taps * Stride == RawWords, "RAW80 aperture fills each burst");
static_assert(RawWire::PairTicks == Taps * Stride * 4u, "RAW80 wire sample cadence");

struct Session {
    RawWire::Frame queue[FrameQueue];
    uint32_t readyStatus, lastClient, lastStart;
    uint16_t sequence;
    uint8_t token, write, read;
    bool stop, exposed, dropped;
};

struct Burst {
    uint32_t start;
    uint32_t samples[RawWords / Stride];
    bool valid;
};

inline __attribute__((always_inline)) void clearSpi() {
    SPI1S = SlaveMode | SPISSRES;
    SPI1S = SlaveMode;
}

inline __attribute__((always_inline)) bool decodeControl(RawWire::Command &command) {
    const uint32_t words[3] = {SPI1W(0), SPI1W(1), SPI1W(2)};
    return RawWire::parseCommand(reinterpret_cast<const uint8_t *>(words), command);
}

inline __attribute__((always_inline)) void expose(Session &session) {
    session.exposed = session.read != session.write;
    if (!session.exposed) {
        SPI1W(8) = 0;
        return;
    }
    const RawWire::Frame &frame = session.queue[session.read];
    SPI1W(8) = frame.tag | (uint32_t(frame.sequence) << 16);
    SPI1W(9) = frame.firstCycles;
    for (unsigned i = 0; i < RawWire::Samples / 2; ++i) {
        const auto &a = frame.iq[i * 2], &b = frame.iq[i * 2 + 1];
        SPI1W(10 + i) = uint8_t(a.i) | (uint32_t(uint8_t(a.q)) << 8) |
                        (uint32_t(uint8_t(b.i)) << 16) | (uint32_t(uint8_t(b.q)) << 24);
    }
    SPI1W(14) = frame.crc;
}

static IRAM_ATTR __attribute__((noinline)) void service(Session &session, Stats &stats) {
    const uint32_t status = SPI1S;
    if (!(status & SpiDone)) return;

    // Publish only after a recognized SPI opcode has finished. Reading the
    // GPIO input during HSPI pin mux is diagnostic, not a publication signal.
    stats.spiCompletedLow += !(GPI & RearChipSelect);
    if (status & SPISWBIS) {
        ++stats.spiWrites;
        RawWire::Command command;
        if (decodeControl(command) && command.type == RawWire::Stop && command.session == session.token) {
            session.stop = true;
        }
    }
    if (status & SPISRBIS) {
        ++stats.spiReads;
        if (session.exposed) {
            session.exposed = false;
            session.read = (session.read + 1u) & (FrameQueue - 1u);
            ++stats.read;
        }
    }
    stats.spiStatus += bool(status & SPISRSIS);
    if (status & (SPISRBIS | SPISRSIS)) session.lastClient = cycles();

    SPI1S = SlaveMode | SPISSRES;
    const bool wasExposed = session.exposed;
    expose(session);
    if (session.exposed && !wasExposed) ++stats.published;
    SPI1WS = session.readyStatus;
    barrier();
    SPI1S = SlaveMode;
}

inline __attribute__((always_inline)) bool guardsIntact() {
    for (unsigned i = 0; i < 16u; ++i) {
        if (rawCaptureStorage.guard[i] != (GuardMarker ^ i)) return false;
    }
    return true;
}

inline __attribute__((always_inline)) int32_t rawI(uint32_t word) { return int32_t(word << 22) >> 22; }
inline __attribute__((always_inline)) int32_t rawQ(uint32_t word) { return int32_t(word << 12) >> 22; }

inline __attribute__((always_inline)) int8_t quantize(int32_t sum) {
    // Q14 weights, mean of sixteen samples, then signed 10-bit ADC to 8-bit.
    const int32_t scaled = (sum + (1 << 19)) >> 20;
    return int8_t(scaled < -128 ? -128 : scaled > 127 ? 127 : scaled);
}

static IRAM_ATTR __attribute__((noinline)) void enqueue(Session &session, const Burst &burst, Stats &stats) {
    service(session, stats);
    const uint16_t sequence = session.sequence++;
    const uint8_t next = (session.write + 1u) & (FrameQueue - 1u);
    if (next == session.read) {
        session.dropped = true;
        ++stats.dropped;
        return;
    }
    RawWire::Frame &frame = session.queue[session.write];
    frame.tag = RawWire::tag(session.token, (burst.valid ? 0u : RawWire::Invalid) |
                           (session.dropped ? RawWire::Discontinuity : 0u));
    frame.sequence = sequence;
    frame.firstCycles = burst.start + CenterOffset;
    for (unsigned i = 0; i < RawWire::Samples; ++i) {
        int32_t sumI = 0, sumQ = 0;
        if (burst.valid) {
            // Rotate symmetric taps to the slot centre before averaging at IF -80 kHz.
            constexpr int16_t cosine[] = {11943, 13009, 13943, 14736, 15380, 15869, 16198, 16363};
            constexpr int16_t sine[] = {11216, 9960, 8604, 7162, 5647, 4075, 2461, 823};
            const uint32_t* samples = burst.samples + i * Taps;
            #pragma GCC unroll 8
            for (unsigned tap = 0; tap < Taps / 2u; ++tap) {
                const uint32_t left = samples[tap], right = samples[Taps - 1u - tap];
                const int32_t iL = rawI(left), qL = rawQ(left), iR = rawI(right), qR = rawQ(right);
                sumI += cosine[tap] * (iL + iR) + sine[tap] * (qL - qR);
                sumQ += cosine[tap] * (qL + qR) + sine[tap] * (iR - iL);
            }
        }
        frame.iq[i] = {quantize(sumI), quantize(sumQ)};
        if (i == RawWire::Samples / 2u - 1u) service(session, stats);
    }
    service(session, stats);
    frame.crc = RawWire::crc16(&frame, offsetof(RawWire::Frame, crc));
    session.dropped = false;
    session.write = next;
}

inline __attribute__((always_inline)) void copyDisarmed(uint32_t *dest) {
    const volatile uint32_t *source = rawCaptureStorage.words;
    const volatile uint32_t *const end = source + RawWords;
    const uint32_t step = Stride * sizeof(uint32_t);
    uint32_t sample;
    __asm__ volatile(
        "memw\n"
        "1: l32i %[sample], %[source], 0\n"
        "s32i %[sample], %[dest], 0\n"
        "add %[source], %[source], %[step]\n"
        "addi %[dest], %[dest], 4\n"
        "bltu %[source], %[end], 1b\n"
        "memw"
        : [sample] "=&a"(sample), [source] "+&a"(source), [dest] "+&a"(dest)
        : [step] "a"(step), [end] "a"(end) : "memory");
}

static IRAM_ATTR __attribute__((noinline)) Result receive(const RawWire::Command &command,
                                                         uint32_t cpuKHz, Stats &stats) {
    Session session{};
    Burst scratch;
    session.token = command.session;
    session.readyStatus = RawWire::status(RawWire::Starting, command.session, 0);
    session.lastClient = cycles();
    const uint32_t captureTimeout = cpuKHz;
    const uint32_t clientTimeout = cpuKHz * 500u;
    bool havePrevious = false;
    for (;;) {
        // Leave time for the 10 MHz master to retire each 26-byte frame.
        // Delay the next trigger without changing the RAW ADC aperture.
        while (havePrevious && cycles() - session.lastStart < MinimumBurstInterval) {
            service(session, stats);
            if (session.stop) return Stopped;
        }
        // Preserve this ordering around the hardware SRAM boundary.
        rawCaptureStorage.words[0] = FirstMarker;
        rawCaptureStorage.words[RawWords - 1] = LastMarker;
        write32(RawControl, (RawWords + 1u) | 0x8000u);
        barrier();
        write32(RawControl, read32(RawControl) | Arm);
        barrier();
        const uint32_t armed = read32(RawControl);
        const uint32_t started = cycles();
        write32(RawControl, armed | Pulse);
        barrier();
        write32(RawControl, read32(RawControl) & ~Pulse);
        barrier();
        uint32_t done = read32(RawControl);
        bool sawBusy = !(armed & Done) || !(done & Done);
        if (havePrevious) enqueue(session, scratch, stats);
        while (!(done & Done) && cycles() - started < captureTimeout) {
            sawBusy = true;
            service(session, stats);
            done = read32(RawControl);
        }
        const uint32_t elapsed = cycles() - started;
        const uint32_t captureStatus = read32(RawStatus);
        write32(RawControl, read32(RawControl) & ~Arm);
        barrier();
        if (read32(RawControl) & Arm) return Disarm;
        if ((stats.bursts & 127u) == 0 && !guardsIntact()) return Memory;
        const bool valid = sawBusy && (done & Done) &&
                           ((captureStatus >> 16) & 0x3fffu) == RawWords + 1u &&
                           (captureStatus & 0x3fffu) == RawWords &&
                           elapsed >= RawCycles * 90u / 100u && elapsed <= RawCycles * 120u / 100u &&
                           rawCaptureStorage.words[0] != FirstMarker &&
                           rawCaptureStorage.words[RawWords - 1] != LastMarker;
        if (!stats.bursts && !valid) return Cadence;
        if (valid) copyDisarmed(scratch.samples);
        else ++stats.invalid;
        scratch.start = started;
        scratch.valid = valid;
        havePrevious = true;
        if (stats.bursts) {
            const uint32_t gap = started - session.lastStart;
            if (gap > stats.longestGap) stats.longestGap = gap;
        } else {
            session.readyStatus = RawWire::status(RawWire::Active, session.token, cpuKHz);
            SPI1WS = session.readyStatus;
        }
        session.lastStart = started;
        ++stats.bursts;
        service(session, stats);
        if (session.stop) return Stopped;
        if (cycles() - session.lastClient > clientTimeout) return LinkIdle;
        if ((stats.bursts & 63u) == 0) LivePlatform::feed();
    }
}

}

IRAM_ATTR __attribute__((noinline)) bool isCommand() { return (SPI1W(0) & 0xffffu) == 0x536eu; }

IRAM_ATTR __attribute__((noinline)) bool readCommand(RawWire::Command &command) {
    const bool parsed = decodeControl(command);
    clearSpi();
    return parsed;
}

IRAM_ATTR __attribute__((noinline)) Result run(const RawWire::Command &command, LivePlatform::Clock &clock,
                                               Stats &stats) {
    if (command.frequencyHz < 2400000000u + IfOffsetHz || command.frequencyHz > 2483500000u ||
        command.gain > 29 || command.type != RawWire::Start) return BadCommand;
    if (uintptr_t(&_data_start) != Bank0 || uintptr_t(&rawCaptureStorage.words[0]) != Bank0 ||
        uintptr_t(&rawCaptureStorage.guard[0]) != Bank0 + 0x2000u ||
        uintptr_t(&_bss_start) < Bank0 + sizeof(rawCaptureStorage)) return Memory;
    if (!LivePlatform::armRawRx(command.frequencyHz - IfOffsetHz, command.gain)) return Tune;
    for (unsigned i = 0; i < 16u; ++i) rawCaptureStorage.guard[i] = GuardMarker ^ i;
    write32(RawControl, read32(RawControl) & ~Arm);
    barrier();
    Result result = Disarm;
    if (!(read32(RawControl) & Arm)) {
        result = Clock;
        if (LivePlatform::boostRawRx320(clock)) {
            stats.capturedCpuKHz = clock.cpuKHz;
            SPI1S = SlaveMode | SPISSRES;
            SPI1S1 = (31u << SPIS1LSTA) | ((RawWire::DataBytes * 8u - 1u) << SPIS1LBUF) |
                     (7u << SPIS1LWBA) | (7u << SPIS1LRBA) | SPIS1RSTA;
            SPI1W(8) = 0;
            SPI1WS = RawWire::status(RawWire::Starting, command.session, 0);
            barrier();
            SPI1S = SlaveMode;
            result = receive(command, clock.cpuKHz, stats);
        }
    }
    write32(RawControl, read32(RawControl) & ~Arm);
    barrier();
    LivePlatform::stopRawRx(clock);
    return result;
}

}
