#pragma once

#include "platform/platform.h"
#include "raw_wire.h"

struct RawCaptureStorage {
    volatile uint32_t words[2048];
    volatile uint32_t guard[16];
};
static_assert(sizeof(RawCaptureStorage) == 0x2040u, "RAW BANK0 allocation");
extern RawCaptureStorage rawCaptureStorage;

namespace RawRear {

enum Result : uint8_t { Stopped, BadCommand, Memory, Tune, Clock, Cadence, Disarm, LinkIdle };

struct Stats {
    uint32_t bursts, invalid, published, read, dropped, longestGap, capturedCpuKHz;
    uint32_t spiReads, spiWrites, spiStatus, spiCompletedLow;
};

// Called from the WEMOv2 idle dispatcher. Classic TX packets are unaffected.
bool isCommand();
bool readCommand(RawWire::Command &command);
Result run(const RawWire::Command &command, LivePlatform::Clock &clock, Stats &stats);

}
