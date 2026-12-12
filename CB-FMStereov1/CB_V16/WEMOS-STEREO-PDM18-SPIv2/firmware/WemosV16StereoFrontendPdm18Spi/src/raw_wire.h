#pragma once

#include <stddef.h>
#include <stdint.h>

namespace RawWire {

constexpr uint8_t WriteBuffer = 0x02;
constexpr uint8_t ReadBuffer = 0x03;
constexpr uint8_t ReadStatus = 0x04;
constexpr unsigned LegacyBytes = 32;
constexpr unsigned DataBytes = 26;
constexpr unsigned Samples = 8;
constexpr uint32_t PairTicks = 1024;

constexpr uint8_t Start = 1;
constexpr uint8_t Stop = 2;
constexpr unsigned ControlBytes = 12;
constexpr uint16_t DataTag = 0xa200;
constexpr uint16_t Invalid = 1;
constexpr uint16_t Discontinuity = 2;
constexpr uint32_t StateMask = 0xf8000000u;
constexpr uint32_t Active = 0xc0000000u;
constexpr uint32_t Rejected = 0xc8000000u;
constexpr uint32_t Starting = 0xd0000000u;
constexpr uint32_t StateValueMask = 0x7ffffu;
constexpr uint32_t LegacyStatus = 0x53500000u;

struct IQ {
    int8_t i;
    int8_t q;
};

struct Frame {
    uint16_t tag;
    uint16_t sequence;
    uint32_t firstCycles;
    IQ iq[Samples];
    uint16_t crc;
};
static_assert(offsetof(Frame, iq) == 8 && offsetof(Frame, crc) == 24, "RAW wire offsets");

struct Command {
    uint32_t frequencyHz;
    uint8_t gain;
    uint8_t type;
    uint8_t session;
};

inline __attribute__((always_inline)) uint16_t crc16(const void *data, unsigned bytes) {
    const auto *input = static_cast<const uint8_t *>(data);
    uint16_t crc = 0xffffu;
    while (bytes--) {
        crc = uint16_t((crc >> 8) | (crc << 8));
        crc ^= *input++;
        crc ^= (crc & 255u) >> 4;
        crc ^= uint16_t(crc << 12);
        crc ^= uint16_t((crc & 255u) << 5);
    }
    return crc;
}

inline __attribute__((always_inline)) uint16_t tag(uint8_t session, uint16_t flags = 0) {
    return DataTag | (uint16_t(session & 31u) << 3) | (flags & 7u);
}

inline __attribute__((always_inline)) uint32_t status(uint32_t state, uint8_t session, uint32_t value) {
    return state | (uint32_t(session) << 19) | (value & StateValueMask);
}

inline __attribute__((always_inline)) uint8_t statusSession(uint32_t value) {
    return uint8_t((value >> 19) & 31u);
}

inline __attribute__((always_inline)) bool commandPrefix(const uint8_t *data) {
    return data[0] == 0x6e && data[1] == 0x53;
}

inline __attribute__((always_inline)) bool parseCommand(const uint8_t *data, Command &out) {
    if (!commandPrefix(data) || (data[2] != Start && data[2] != Stop) || data[9] ||
        crc16(data, 10) != (uint16_t(data[10]) | (uint16_t(data[11]) << 8))) return false;
    out.frequencyHz = uint32_t(data[4]) | (uint32_t(data[5]) << 8) |
                      (uint32_t(data[6]) << 16) | (uint32_t(data[7]) << 24);
    out.gain = data[8];
    out.type = data[2];
    out.session = data[3];
    return true;
}

inline __attribute__((always_inline)) void encodeCommand(uint8_t *data, const Command &command) {
    data[0] = 0x6e;
    data[1] = 0x53;
    data[2] = command.type;
    data[3] = command.session;
    data[4] = uint8_t(command.frequencyHz);
    data[5] = uint8_t(command.frequencyHz >> 8);
    data[6] = uint8_t(command.frequencyHz >> 16);
    data[7] = uint8_t(command.frequencyHz >> 24);
    data[8] = command.gain;
    data[9] = 0;
    const uint16_t crc = crc16(data, 10);
    data[10] = uint8_t(crc);
    data[11] = uint8_t(crc >> 8);
}

} // namespace RawWire
