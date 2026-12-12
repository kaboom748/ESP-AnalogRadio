#pragma once

#include "platform/platform.h"
#include "raw_wire.h"

namespace RawLink {

struct Diagnostics {
    uint32_t readsStarted;
    uint32_t readsFinished;
    uint32_t received;
    uint32_t invalid;
    uint32_t missing;
    uint32_t duplicates;
    uint32_t empty;
    uint32_t badHeader;
    uint32_t badCrc;
    uint32_t backward;
    uint32_t timeouts;
    uint32_t maxGapCycles;
    uint32_t sourceCpuKHz;
    uint32_t lastStatus;
    uint32_t firstWireWord0;
    uint32_t firstWireWord1;
    uint32_t lastWireWord0;
    uint32_t lastWireWord1;
    uint32_t stopWrites;
};

bool start(LivePlatform::Clock clock, uint32_t frequencyHz, uint8_t gain);
bool service(uint32_t now, RawWire::Frame &frame);
bool running();
bool stop();
uint32_t sourceCpuKHz();
Diagnostics diagnostics();

} // namespace RawLink
