#include <Arduino.h>
#include <esp8266_peri.h>

#include "raw_link.h"

namespace RawLink {
namespace {

constexpr unsigned ChipSelect = 5;
constexpr uint32_t SelectMask = 1u << ChipSelect;
constexpr uint32_t StatusBytes = 5;
constexpr uint32_t DataWireBytes = RawWire::DataBytes + 2;
constexpr uint32_t DataWireWords = DataWireBytes / sizeof(uint32_t);
static_assert(DataWireBytes == 28 && sizeof(RawWire::Frame) == 28, "RAW SPI word packing");

enum class Phase : uint8_t { Off, Idle, Reading, Fault };

Diagnostics stats;
Phase phase;
uint32_t cyclesPerUs;
uint32_t nextSelect;
uint32_t transferDeadline;
uint32_t lastReceive;
uint32_t previousSourceTime;
uint16_t previousSequence;
uint8_t session;
uint8_t lastSession;
bool haveSequence;
RawWire::Frame pendingFrame;
bool pending;

inline __attribute__((always_inline)) uint32_t clockRegister(uint32_t divider) {
    return ((divider - 1u) << 12) | ((divider / 2u - 1u) << 6) | (divider - 1u);
}

inline __attribute__((always_inline)) bool reached(uint32_t now, uint32_t at) {
    return int32_t(now - at) >= 0;
}

inline __attribute__((always_inline)) void deselect() {
    GPOS = SelectMask;
    LivePlatform::barrier();
}

inline __attribute__((always_inline)) void dataBits(unsigned bytes) {
    const uint32_t lastBit = bytes * 8u - 1u;
    SPI1U1 = (lastBit << SPILMOSI) | (lastBit << SPILMISO);
}

inline __attribute__((always_inline)) void selectAndStart() {
    GPOC = SelectMask;
    LivePlatform::barrier();
    SPI1CMD = SPIBUSY;
}

LIVE_IRAM_SECTION("rawSpiWait") void waitUs(uint32_t microseconds) {
    const uint32_t deadline = LivePlatform::cycles() + microseconds * cyclesPerUs;
    while (!reached(LivePlatform::cycles(), deadline)) LivePlatform::feed();
}

LIVE_IRAM_SECTION("rawSpiDrain") bool waitForTransfer(uint32_t microseconds) {
    const uint32_t deadline = LivePlatform::cycles() + microseconds * cyclesPerUs;
    while (SPI1CMD & SPIBUSY) {
        if (reached(LivePlatform::cycles(), deadline)) {
            ++stats.timeouts;
            deselect();
            return false;
        }
        LivePlatform::feed();
    }
    deselect();
    return true;
}

LIVE_IRAM_SECTION("rawSpiStatus") uint32_t readStatus() {
    if (SPI1CMD & SPIBUSY) return 0;
    dataBits(StatusBytes);
    SPI1W0 = RawWire::ReadStatus;
    SPI1W1 = 0;
    selectAndStart();
    if (!waitForTransfer(180)) return 0;
    const uint32_t value = (SPI1W0 >> 8) | (SPI1W1 << 24);
    stats.lastStatus = value;
    return value;
}

LIVE_IRAM_SECTION("rawSpiCommand") bool send(const RawWire::Command &command, unsigned payloadLength) {
    if (SPI1CMD & SPIBUSY) return false;
    uint32_t words[9]{};
    auto *bytes = reinterpret_cast<uint8_t *>(words);
    bytes[0] = RawWire::WriteBuffer;
    RawWire::encodeCommand(bytes + 2, command);
    const unsigned length = payloadLength + 2;
    dataBits(length);
    for (unsigned i = 0; i < (length + 3u) / 4u; ++i) (&SPI1W0)[i] = words[i];
    selectAndStart();
    return waitForTransfer(180);
}

inline __attribute__((always_inline)) bool legacyIdle(uint32_t status) {
    const auto state = uint8_t(status >> 8);
    return (status & 0xffff0000u) == RawWire::LegacyStatus && state <= 3u && state != 1u;
}

inline __attribute__((always_inline)) bool sessionState(uint32_t status, uint32_t state, uint8_t id) {
    return (status & RawWire::StateMask) == state && RawWire::statusSession(status) == id;
}

// Only the startup and shutdown handshakes poll status. Data reads leave
// as much of the roughly 26 us RAW burst period as possible to the rear.
LIVE_IRAM_SECTION("rawSpiStop") bool stopPeer(uint8_t id, uint32_t timeoutUs) {
    if (!waitForTransfer(120)) return false;
    waitUs(18);
    SPI1CLK = clockRegister(40);
    const uint32_t deadline = LivePlatform::cycles() + timeoutUs * cyclesPerUs;
    uint32_t nextWrite = LivePlatform::cycles();
    do {
        const uint32_t now = LivePlatform::cycles();
        if (reached(now, nextWrite)) {
            if (send({0, 0, RawWire::Stop, id}, RawWire::DataBytes)) ++stats.stopWrites;
            nextWrite = now + 1800u * cyclesPerUs;
            waitUs(35);
        }
        const uint32_t status = readStatus();
        if (legacyIdle(status) || sessionState(status, RawWire::Rejected, id)) return true;
        waitUs(270);
    } while (!reached(LivePlatform::cycles(), deadline));
    return false;
}

LIVE_IRAM_SECTION("rawSpiRelease") void release() {
    // Float CS so a rear reset can sample GPIO15's own boot-strap pulldown.
    GPOC = SelectMask;
    GPEC = SelectMask;
    LivePlatform::barrier();
    pinMode(14, INPUT);
    pinMode(12, INPUT);
    pinMode(13, INPUT);
    phase = Phase::Off;
}

LIVE_IRAM_SECTION("rawSpiCollect") bool collect(RawWire::Frame &frame, uint32_t now) {
    uint32_t words[DataWireWords];
    stats.lastWireWord0 = SPI1W0;
    stats.lastWireWord1 = SPI1W1;
    if (++stats.readsFinished == 1u) {
        stats.firstWireWord0 = stats.lastWireWord0;
        stats.firstWireWord1 = stats.lastWireWord1;
    }
    uint32_t current = stats.lastWireWord0;
    for (unsigned i = 0; i + 1u < DataWireWords; ++i) {
        const uint32_t next = (&SPI1W0)[i + 1u];
        words[i] = (current >> 16) | (next << 16);
        current = next;
    }
    words[DataWireWords - 1u] = current >> 16;
    __builtin_memcpy(&frame, words, sizeof(frame));
    if (!frame.tag) {
        ++stats.empty;
        return false;
    }
    if ((frame.tag & 0xfff8u) != RawWire::tag(session)) {
        ++stats.badHeader;
        return false;
    }
    if (frame.crc != RawWire::crc16(&frame, offsetof(RawWire::Frame, crc))) {
        ++stats.badCrc;
        return false;
    }
    if (haveSequence) {
        const uint16_t step = uint16_t(frame.sequence - previousSequence);
        if (!step) {
            ++stats.duplicates;
            return false;
        }
        const uint32_t gap = frame.firstCycles - previousSourceTime;
        if (step >= 0x8000u || int32_t(gap) <= 0) {
            ++stats.backward;
            return false;
        }
        stats.missing += step - 1u;
        if (gap > stats.maxGapCycles) stats.maxGapCycles = gap;
    }
    haveSequence = true;
    previousSequence = frame.sequence;
    previousSourceTime = frame.firstCycles;
    lastReceive = now;
    ++stats.received;
    if (frame.tag & RawWire::Invalid) ++stats.invalid;
    return true;
}

} // namespace

LIVE_IRAM_SECTION("rawSpiBegin") bool start(LivePlatform::Clock clock, uint32_t frequencyHz, uint8_t gain) {
    if (phase != Phase::Off || clock.cpuKHz < 317000u || clock.cpuKHz > 323000u ||
        clock.busKHz < 158400u || clock.busKHz > 161600u || gain > 29u) return false;
    stats = {};
    haveSequence = false;
    pending = false;
    cyclesPerUs = (clock.cpuKHz + 500u) / 1000u;
    lastSession = uint8_t(lastSession % 31u + 1u);
    session = lastSession;

    pinMode(14, SPECIAL);
    pinMode(12, SPECIAL);
    pinMode(13, SPECIAL);
    pinMode(ChipSelect, INPUT);
    GPOS = SelectMask;
    GPES = SelectMask;
    SPI1S = 0;
    SPI1C = 0;
    SPI1C1 = 0;
    SPI1C2 = 0;
    GPMUX &= ~(1u << 9);
    SPI1CLK = clockRegister(40);
    SPI1U = SPIUMOSI | SPIUDUPLEX | SPIUSSE;
    SPI1P &= ~(1u << 29);
    LivePlatform::barrier();

    waitUs(25);
    const uint32_t preflight = LivePlatform::cycles() + 38000u * cyclesPerUs;
    uint32_t state = 0;
    do {
        state = readStatus();
        if (legacyIdle(state) || (state & RawWire::StateMask) == RawWire::Rejected) break;
        if ((state & RawWire::StateMask) == RawWire::Active && stopPeer(RawWire::statusSession(state), 12000)) {
            state = stats.lastStatus;
            break;
        }
        waitUs(220);
    } while (!reached(LivePlatform::cycles(), preflight));
    if (!legacyIdle(state) && (state & RawWire::StateMask) != RawWire::Rejected) {
        release();
        return false;
    }

    waitUs(20);
    const RawWire::Command request{frequencyHz, gain, RawWire::Start, session};
    if (!send(request, RawWire::LegacyBytes)) {
        release();
        return false;
    }
    const uint32_t sentAt = LivePlatform::cycles();
    const uint32_t deadline = sentAt + 172000u * cyclesPerUs;
    uint32_t retryAt = sentAt + 8000u * cyclesPerUs;
    unsigned attempts = 1;
    do {
        waitUs(360);
        state = readStatus();
        if (sessionState(state, RawWire::Active, session)) {
            const uint32_t rearClock = state & RawWire::StateValueMask;
            if (rearClock < 317000u || rearClock > 323000u) break;
            stats.sourceCpuKHz = rearClock;
            // The legacy TX streaming link already uses this 10 MHz divider.
            SPI1CLK = clockRegister(16);
            dataBits(DataWireBytes);
            lastReceive = LivePlatform::cycles();
            nextSelect = lastReceive + 18u * cyclesPerUs;
            phase = Phase::Idle;
            return true;
        }
        if (sessionState(state, RawWire::Rejected, session)) {
            release();
            return false;
        }
        // Hold short control lines in the UART FIFO until the RX handshake
        // settles. Give the command parser a turn if the FIFO nears capacity.
        if ((LivePlatform::read32(0x6000001cu) & 255u) >= 96u) break;
        const uint32_t now = LivePlatform::cycles();
        if (legacyIdle(state) && attempts < 3u && reached(now, retryAt)) {
            waitUs(20);
            if (!send(request, RawWire::LegacyBytes)) break;
            ++attempts;
            retryAt = now + 8000u * cyclesPerUs;
        }
    } while (!reached(LivePlatform::cycles(), deadline));

    stopPeer(session, 20000);
    release();
    return false;
}

LIVE_IRAM_SECTION("rawSpiService") bool service(uint32_t now, RawWire::Frame &frame) {
    if (phase == Phase::Reading) {
        if (!(SPI1CMD & SPIBUSY)) {
            deselect();
            // A selected frame is immutable. Keep the line high long enough
            // for the rear to retire it and expose the next queued frame.
            nextSelect = now + 2u * cyclesPerUs;
            phase = Phase::Idle;
            pending = collect(pendingFrame, now);
            return false;
        }
        if (reached(now, transferDeadline)) {
            ++stats.timeouts;
            deselect();
            phase = Phase::Fault;
        }
        return false;
    }
    if (phase != Phase::Idle) return false;
    if (now - lastReceive >= 100000u * cyclesPerUs) {
        ++stats.timeouts;
        phase = Phase::Fault;
        return false;
    }
    if (reached(now, nextSelect) && !(SPI1CMD & SPIBUSY)) {
        SPI1W0 = RawWire::ReadBuffer;
        selectAndStart();
        ++stats.readsStarted;
        transferDeadline = now + 125u * cyclesPerUs;
        phase = Phase::Reading;
        // Let the caller decode the delivered packet while the hardware
        // reads its successor. No DSP work is needed in the CS-high guard.
        if (pending) {
            frame = pendingFrame;
            pending = false;
            return true;
        }
    }
    return false;
}

LIVE_IRAM_SECTION("rawSpiRunning") bool running() {
    return phase == Phase::Idle || phase == Phase::Reading;
}

LIVE_IRAM_SECTION("rawSpiEnd") bool stop() {
    if (phase == Phase::Off) return true;
    const bool stopped = stopPeer(session, 45000);
    release();
    return stopped;
}

uint32_t sourceCpuKHz() { return stats.sourceCpuKHz; }
Diagnostics diagnostics() { return stats; }

} // namespace RawLink
