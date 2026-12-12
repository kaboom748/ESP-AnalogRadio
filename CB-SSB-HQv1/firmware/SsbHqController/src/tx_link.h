#pragma once

#include <stdint.h>

namespace TxLink {

void begin(uint8_t side, uint8_t power, unsigned bandwidthHz, uint8_t pilotMask);
void close();
bool active();
bool playing();
const char* error();

// Called once per ADC slot with interrupts masked. Disjoint SPI and UART
// transfers advance without waiting on either peripheral.
void service(uint32_t now);
struct RenderTimes {
    uint32_t filterPeak;
    uint32_t polarPeak;
    uint32_t samples;
};

struct LinkStats {
    uint32_t acceptedSamples;
    uint32_t audioWrites;
    uint32_t retransmits;
    uint32_t statusReads;
    uint32_t invalidStatusReads;
    uint32_t pendingPolls;
    uint32_t emptyPolls;
    uint32_t peakQueuedSamples;
    uint32_t peakPendingCycles;
    uint8_t faultPacket;
};

// Advance up to two stages inside the remaining DSP slot's cycle budget.
void renderUntil(uint32_t cycleDeadline);
uint32_t renderWorstCycles();
RenderTimes renderTimes();
LinkStats linkStats();
void correction(int32_t rawMilliHz, int32_t trimMilliHz, bool locked);

}  // namespace TxLink
