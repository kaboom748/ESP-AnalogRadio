#pragma once

#include <stdint.h>
#include "platform/platform.h"

namespace FrontendLink {

constexpr unsigned DefaultCellsPerSample = 18;
constexpr unsigned SamplesPerBlock = 14;
constexpr unsigned BytesPerBlock = SamplesPerBlock * sizeof(int16_t);

struct Diagnostics {
    uint32_t acknowledged, badStatus, lastStatus, peakAckCycles;
    uint32_t badDataStatus, firstBadDataStatus, lastBadStatus, badReadWord0, badReadWord1;
    uint32_t peakWriteCycles;
};

// A final packet may hold zero to SamplesPerBlock valid LE samples.
bool begin(LivePlatform::Clock clock);
bool start(uint32_t carrierHz, uint8_t power, unsigned cellsPerSample, bool paced, bool damped);
bool push(uint8_t sequence, bool final, unsigned samples, const uint8_t (&payload)[BytesPerBlock]);
bool service();
bool drain();
bool finish();
Diagnostics diagnostics();

} // namespace FrontendLink
