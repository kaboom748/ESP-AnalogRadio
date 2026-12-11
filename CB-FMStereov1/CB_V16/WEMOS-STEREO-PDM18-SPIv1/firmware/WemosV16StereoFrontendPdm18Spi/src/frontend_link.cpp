#include <Arduino.h>
#include <esp8266_peri.h>

#include "frontend_link.h"

namespace FrontendLink {
namespace {

constexpr uint8_t ChipSelect = 5;
constexpr uint32_t ChipSelectMask = 1u << ChipSelect;
constexpr uint32_t PeerSignature = 0x53500000u;
constexpr uint32_t PeerMask = 0xffff0000u;
constexpr uint8_t WriteData = 0x02u;
constexpr uint8_t ReadStatus = 0x04u;
constexpr unsigned WireWords = 9;
constexpr unsigned WriteBytes = 34;
constexpr unsigned StatusBytes = 5;
constexpr unsigned PacketAckGuardUs = 50;
constexpr unsigned StatusTurnaroundUs = 12;
constexpr uint32_t clockRegister(uint32_t divider) {
    return ((divider - 1u) << 12) | ((divider / 2u - 1u) << 6) | (divider - 1u);
}
constexpr uint32_t StreamingClock = clockRegister(16);
// An empty FINAL is outside audio streaming and waits for the rear to stop.
constexpr uint32_t ControlClock = clockRegister(40);

enum class Phase : uint8_t { Off, Idle, Queued, Writing, Gap, Reading, Fault };
enum class Pending : uint8_t { PeerReady, Start, Block, Final };

Phase phase = Phase::Off;
Pending pending;
Diagnostics stats;
uint32_t words[WireWords];
uint32_t cyclesPerMs, cyclesPerUs;
uint32_t eligible, expires, queuedAt, writeStartedAt;
uint8_t expectedSequence, priorState;
bool emptyFinal;

inline __attribute__((always_inline)) bool reached(uint32_t now, uint32_t at) {
    return int32_t(now - at) >= 0;
}

inline __attribute__((always_inline)) void dataBits(unsigned bytes) {
    const uint32_t lastBit = bytes * 8u - 1u;
    SPI1U1 = (lastBit << SPILMOSI) | (lastBit << SPILMISO);
}

inline __attribute__((always_inline)) void deselect(uint32_t now) {
    GPOS = ChipSelectMask;
    LivePlatform::barrier();
    eligible = now + 6u * cyclesPerUs;
}

inline __attribute__((always_inline)) void trigger() {
    GPOC = ChipSelectMask;
    LivePlatform::barrier();
    SPI1CMD = SPIBUSY;
}

LIVE_IRAM_SECTION("spiAck") bool acknowledge(uint32_t word0, uint32_t word1, uint32_t now) {
    const uint32_t status = (word0 >> 8) | (word1 << 24);
    if ((status & PeerMask) != PeerSignature || uint8_t(status >> 8) > 3u) {
        ++stats.badStatus;
        stats.lastBadStatus = status;
        stats.badReadWord0 = word0;
        stats.badReadWord1 = word1;
        if (pending == Pending::Block || pending == Pending::Final) {
            if (!stats.badDataStatus++) stats.firstBadDataStatus = status;
        }
        return false;
    }
    stats.lastStatus = status;
    const uint8_t peer = uint8_t(status >> 8);
    const uint8_t next = uint8_t(status);
    if (pending == Pending::PeerReady) {
        if (peer != 1u) {
            priorState = peer;
            return true;
        }
        return false;
    }
    if (pending == Pending::Start) {
        if (peer == 3u && priorState != 3u) phase = Phase::Fault;
        return peer == 1u && next == 0u;
    }
    if (peer == 3u || (peer == 2u && pending != Pending::Final)) phase = Phase::Fault;
    const uint8_t expectedState = pending == Pending::Final ? 2u : 1u;
    if (peer != expectedState) return false;
    // After START has acknowledged Active/0, only accepting a FINAL can
    // produce Done. The terminal state also confirms an empty session when
    // the first status byte is read as zero during the rear clock change.
    if (next != expectedSequence && !(pending == Pending::Final && emptyFinal && next == 0u)) return false;

    ++stats.acknowledged;
    if (pending == Pending::Block) {
        const uint32_t cycles = now - queuedAt;
        if (cycles > stats.peakAckCycles) stats.peakAckCycles = cycles;
    }
    return true;
}

} // namespace

LIVE_IRAM_SECTION("spiLinkBegin") bool begin(LivePlatform::Clock clock) {
    stats = {};
    if (clock.cpuKHz < 300000u || clock.busKHz < 150000u || clock.busKHz > 170000u) return false;
    cyclesPerMs = clock.cpuKHz;
    cyclesPerUs = (clock.cpuKHz + 500u) / 1000u;
    pinMode(14, SPECIAL);
    pinMode(12, SPECIAL);
    pinMode(13, SPECIAL);
    // GPIO5 is the manual CS. At rest it is an input so the rear's GPIO15
    // boot strap can be pulled low by its board during reset.
    pinMode(ChipSelect, INPUT);
    GPOS = ChipSelectMask;
    GPES = ChipSelectMask;
    SPI1S = 0;
    SPI1C = 0;
    SPI1C1 = 0;
    SPI1C2 = 0;
    GPMUX &= ~(1u << 9);
    SPI1CLK = StreamingClock;
    SPI1U = SPIUMOSI | SPIUDUPLEX | SPIUSSE;
    SPI1P &= ~(1u << 29);
    LivePlatform::barrier();
    eligible = LivePlatform::cycles() + 25u * cyclesPerUs;
    phase = Phase::Idle;
    return true;
}

LIVE_IRAM_SECTION("spiLinkService") bool service() {
    if (phase == Phase::Idle) return true;
    if (phase == Phase::Fault || phase == Phase::Off) return false;
    const uint32_t now = LivePlatform::cycles();
    if (reached(now, expires)) {
        deselect(now);
        phase = Phase::Fault;
        return false;
    }

    switch (phase) {
        case Phase::Queued:
            if (!reached(now, eligible) || (SPI1CMD & SPIBUSY)) break;
            dataBits(WriteBytes);
            for (unsigned i = 0; i < WireWords; ++i) (&SPI1W0)[i] = words[i];
            trigger();
            writeStartedAt = LivePlatform::cycles();
            phase = Phase::Writing;
            break;
        case Phase::Writing:
            if (SPI1CMD & SPIBUSY) break;
            deselect(now);
            if (now - writeStartedAt > stats.peakWriteCycles) stats.peakWriteCycles = now - writeStartedAt;
            // Let the rear copy the packet and clear its write-complete flag
            // before the next SPI transaction changes the slave registers.
            if (pending == Pending::Block || pending == Pending::Final) {
                eligible = now + PacketAckGuardUs * cyclesPerUs;
            }
            phase = Phase::Gap;
            break;
        case Phase::Gap:
            if (!reached(now, eligible) || (SPI1CMD & SPIBUSY)) break;
            dataBits(StatusBytes);
            SPI1W0 = ReadStatus;
            SPI1W1 = 0;
            trigger();
            phase = Phase::Reading;
            break;
        case Phase::Reading: {
            if (SPI1CMD & SPIBUSY) break;
            const uint32_t word0 = SPI1W0;
            const uint32_t word1 = SPI1W1;
            deselect(now);
            // After any status read, let the rear poll and rearm the command
            // decoder before asserting CS again, including after a valid ACK.
            eligible = now + StatusTurnaroundUs * cyclesPerUs;
            if (acknowledge(word0, word1, now)) {
                phase = Phase::Idle;
            } else if (phase != Phase::Fault) {
                if (pending != Pending::Block) eligible = now + 200u * cyclesPerUs;
                phase = Phase::Gap;
            }
            break;
        }
        default:
            break;
    }
    return phase != Phase::Fault;
}

LIVE_IRAM_SECTION("spiLinkDrain") bool drain() {
    while (phase != Phase::Idle && service()) LivePlatform::feed();
    return phase == Phase::Idle;
}

LIVE_IRAM_SECTION("spiLinkStart") bool start(uint32_t carrierHz, uint8_t power, unsigned cellsPerSample,
                                              bool paced, bool damped) {
    if (phase != Phase::Idle) return false;
    pending = Pending::PeerReady;
    expires = LivePlatform::cycles() + 750u * cyclesPerMs;
    phase = Phase::Gap;
    if (!drain()) return false;

    uint8_t version = cellsPerSample == 17u ? 2u : uint8_t(cellsPerSample - 10u);
    if (paced) version |= 0x80u;
    if (damped) version |= 0x40u;
    for (uint32_t &word : words) word = 0;
    auto *packet = reinterpret_cast<uint8_t *>(words);
    packet[0] = WriteData;
    packet[2] = 0xa7u;
    packet[3] = 0x5au;
    packet[4] = 0x91u;
    packet[5] = version;
    packet[6] = uint8_t(carrierHz);
    packet[7] = uint8_t(carrierHz >> 8);
    packet[8] = uint8_t(carrierHz >> 16);
    packet[9] = uint8_t(carrierHz >> 24);
    packet[10] = power;
    uint8_t crc = 0;
    for (unsigned index = 2; index < 11; ++index) {
        crc ^= packet[index];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = uint8_t((crc << 1) ^ ((crc & 0x80u) ? 0x07u : 0u));
        }
    }
    packet[11] = crc;
    pending = Pending::Start;
    expires = LivePlatform::cycles() + 750u * cyclesPerMs;
    phase = Phase::Queued;
    return drain();
}

LIVE_IRAM_SECTION("spiLinkPush") bool push(uint8_t sequence, bool final, unsigned samples,
                                            const uint8_t (&payload)[BytesPerBlock]) {
    if (phase != Phase::Idle || samples > SamplesPerBlock || (!final && samples != SamplesPerBlock)) {
        return false;
    }
    emptyFinal = final && samples == 0u;
    if (emptyFinal) {
        SPI1CLK = ControlClock;
        LivePlatform::barrier();
    }
    auto *packet = reinterpret_cast<uint8_t *>(words);
    packet[0] = WriteData;
    packet[1] = 0;
    packet[2] = 0xc3u;
    packet[3] = sequence;
    packet[4] = uint8_t(samples) | (final ? 0x80u : 0u);
    uint8_t check = packet[2] ^ packet[3] ^ packet[4];
    for (unsigned i = 0; i < BytesPerBlock; ++i) {
        packet[6 + i] = payload[i];
        check ^= payload[i];
    }
    packet[5] = check;
    expectedSequence = uint8_t(sequence + 1u);
    pending = final ? Pending::Final : Pending::Block;
    queuedAt = LivePlatform::cycles();
    expires = queuedAt + (final ? 300u : 2u) * cyclesPerMs;
    phase = Phase::Queued;
    return service();
}

LIVE_IRAM_SECTION("spiLinkFinish") bool finish() {
    const bool complete = phase != Phase::Off && drain();
    GPOC = ChipSelectMask;
    GPEC = ChipSelectMask;
    LivePlatform::barrier();
    pinMode(14, INPUT);
    pinMode(12, INPUT);
    pinMode(13, INPUT);
    phase = Phase::Off;
    return complete;
}

LIVE_IRAM_SECTION("spiLinkDiag") Diagnostics diagnostics() { return stats; }

} // namespace FrontendLink
