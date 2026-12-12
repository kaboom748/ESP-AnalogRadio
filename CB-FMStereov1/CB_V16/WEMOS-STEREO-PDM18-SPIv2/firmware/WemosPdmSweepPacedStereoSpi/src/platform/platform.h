#pragma once

#include "../build_config.h"

#include <stdint.h>

namespace LivePlatform {

struct Clock {
    uint32_t cpuKHz;
    uint32_t busKHz;
};

struct TuneDiagnostics {
    uint32_t loHz, baseMHz, expectedSdm, actualSdm;
    int32_t offsetQ10;
    uint32_t path, coarse, fine, calibrationUs, rollbackLoHz, rollbackSdm;
    uint8_t fault, crystal, locked, attempts, calibrationRestarts, lockedWhileCalibrating;
    uint8_t vcoSeed, vcoResult;
    bool warmTried, warmUsed, rollbackLocked;
};
const TuneDiagnostics &lastTuneDiagnostics();

constexpr uint32_t Tone1 = 0x600005b8u;
constexpr uint32_t Tone2 = 0x600005bcu;
constexpr uint32_t ToneGate = 0x40000u;
constexpr uint32_t ToneKMask = 0x3ffu;

inline uint32_t read32(uint32_t address) {
    return *reinterpret_cast<volatile uint32_t *>(address);
}

inline void write32(uint32_t address, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(address) = value;
}

inline void barrier() { __asm__ volatile("memw" ::: "memory"); }

inline uint32_t cycles() {
    uint32_t value;
    __asm__ volatile("rsr.ccount %0" : "=a"(value));
    return value;
}

inline void feed() { write32(0x60000914u, 0x73u); }

LIVE_IRAM_SECTION("readUart") inline bool readUart(uint8_t &value) {
    if ((read32(0x6000001cu) & 255u) == 0) return false;
    value = uint8_t(read32(0x60000000u));
    return true;
}

inline bool writeUart(uint8_t value) {
    if ((read32(0x6000001cu) >> 16 & 255u) >= 126u) return false;
    write32(0x60000000u, value);
    return true;
}

// The ROM starts runLiveRadio() with interrupts masked and C++ BSS cleared.
bool boot160(Clock &clock);
bool enterPermanent320(Clock &clock);
Clock measureClock();
void setUartBaud(uint32_t baud, Clock clock);
void drainUart();

// Configure the oscillator's LO below the RF carrier by the selected K offset.
// Both tone gates stay closed through arming and boost. Close them before stop.
bool armTx(uint32_t loHz, uint8_t apwr, uint8_t digitalScale = 0, uint16_t centerK = 4);
bool boost320(Clock &clock);
void stopTx(Clock &clock);

// Reserve the SDK PHY for RAW ADC reception. No IQ estimator is configured.
bool armRawRx(uint32_t loHz, uint8_t gain);
bool boostRawRx320(Clock &clock);
void stopRawRx(Clock &clock);
#if LIVE_TX_RF_BENCH
struct TxRfSnapshot {
    Clock clock;
    uint32_t tone1, tone2, pbusCommand, rxControl, txiqMmio;
    uint16_t pbus01, pbus41, pbus02, pbus12, pbus21, pbus71, pbus11, pbus61;
    uint8_t apwr, txcap1, txcap2, txiq15, txiq16, txiq17;
    bool locked;
};

// Retrieved snapshots remain valid after stopTx until the next TX arm attempt.
bool copyTxRfSnapshot(bool boosted, TxRfSnapshot &snapshot);
#endif
#if LIVE_USE_SDK_RF
Clock lastBoostMeasurement();
#endif

// Open the manual RX path at 160 MHz and check a bounded IQ_EST acquisition.
bool armRx(uint32_t loHz);
// Call between IQ runs, with UART output drained. A rejected boost leaves
// RX armed at 160 MHz when clock is nonzero, otherwise the RX path is closed.
bool boostRx320(Clock &clock);
// Return to 160 MHz and retain the current RX tuning if the checks succeed.
bool restoreRx160(Clock &clock);
// Close RX and report whether the command clock is usable.
bool stopRx(Clock &clock);
void stopRx();

#if LIVE_RX_IQ_PROBE
struct RxProbeControl {
    uint16_t rxPath;
    uint16_t original;
    uint16_t applied;
    uint8_t selector;
    uint8_t bank;
};
bool configureRxProbe(unsigned action, RxProbeControl &control);
void restoreRxProbe(const RxProbeControl &control);
#endif

bool rfLocked();
void gateOff();

} // namespace LivePlatform

extern "C" [[noreturn]] void runLiveRadio();
