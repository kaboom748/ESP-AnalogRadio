#pragma once

#include <stddef.h>
#include <stdint.h>

namespace SsbWire {

constexpr uint32_t AudioSampleRate = 36000;
constexpr uint8_t AudioProfile = 5;
constexpr size_t SamplesPerPacket = 12;
constexpr size_t SampleOffset = 8;
constexpr size_t CountOffset = SampleOffset + SamplesPerPacket * 4;
constexpr size_t SessionOffset = CountOffset + 1;
constexpr size_t ChecksumOffset = SessionOffset + 1;
constexpr size_t PacketSize = ChecksumOffset + 2;
constexpr uint8_t Magic = 0x53;
constexpr uint8_t StatusSignature = 0xa0;
constexpr uint8_t WriteBuffer = 0x02;
constexpr uint8_t ReadStatus = 0x04;

enum Kind : uint8_t { Start = 1, Audio, End, Abort };
enum State : uint8_t { Idle, Buffering, Playing, Done, Fault };

inline __attribute__((always_inline)) uint16_t readU16(const uint8_t* bytes) {
    return uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8);
}

inline __attribute__((always_inline)) int16_t readI16(const uint8_t* bytes) {
    return static_cast<int16_t>(readU16(bytes));
}

inline __attribute__((always_inline)) int32_t readI32(const uint8_t* bytes) {
    const uint32_t word = uint32_t(readU16(bytes)) | (uint32_t(readU16(bytes + 2)) << 16);
    return static_cast<int32_t>(word);
}

inline __attribute__((always_inline)) void writeU16(uint8_t* bytes, uint16_t value) {
    bytes[0] = uint8_t(value);
    bytes[1] = uint8_t(value >> 8);
}

inline __attribute__((always_inline)) void writeI32(uint8_t* bytes, int32_t value) {
    const uint32_t word = static_cast<uint32_t>(value);
    writeU16(bytes, uint16_t(word));
    writeU16(bytes + 2, uint16_t(word >> 16));
}

inline __attribute__((always_inline)) uint16_t crc16(const uint8_t* bytes, size_t size,
                                                    uint16_t crc = 0xffff) {
    while (size--) {
        uint16_t folded = (crc >> 8) ^ *bytes++;
        folded ^= folded >> 4;
        crc = uint16_t((crc << 8) ^ (folded << 12) ^ (folded << 5) ^ folded);
    }
    return crc;
}

inline __attribute__((always_inline)) void seal(uint8_t* bytes) {
    writeU16(bytes + ChecksumOffset, crc16(bytes, ChecksumOffset));
}

inline __attribute__((always_inline)) bool valid(const uint8_t* bytes) {
    return bytes[0] == Magic && bytes[SessionOffset] &&
           readU16(bytes + ChecksumOffset) == crc16(bytes, ChecksumOffset);
}

}  // namespace SsbWire
