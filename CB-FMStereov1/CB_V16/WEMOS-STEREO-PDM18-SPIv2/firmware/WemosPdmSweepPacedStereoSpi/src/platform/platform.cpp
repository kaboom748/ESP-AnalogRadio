#include "platform.h"

#ifndef LIVE_USE_SDK_RF
#define LIVE_USE_SDK_RF 0
#endif

#if LIVE_USE_SDK_RF
#include <Arduino.h>
#include <ESP8266WiFi.h>
extern "C" {
#include <ets_sys.h>
#include <user_interface.h>
void set_rf_freq_offset(int, int, int);
void ram_rfpll_set_freq(int, int, int, uint8_t *);
void ram_pbus_debugmode();
void pbus_set_rxbbgain(int);
extern uint8_t chip6_phy_init_ctrl[];
}
#define LIVE_CLOCK_CODE IRAM_ATTR
#else
#define LIVE_CLOCK_CODE
#endif

#ifndef LIVE_RX_RF_GAIN
#define LIVE_RX_RF_GAIN 1
#endif

#if !LIVE_TX_RF_BENCH && (defined(LIVE_TX_RF_MATCH_TXCAP1) || defined(LIVE_TX_RF_MATCH_TXCAP2) || \
    defined(LIVE_TX_RF_MATCH_APWR_REG) || defined(LIVE_TX_RF_MATCH_PBUS_0_1) || \
    defined(LIVE_TX_RF_MATCH_PBUS_4_1) || defined(LIVE_TX_RF_MATCH_PBUS_0_2) || \
    defined(LIVE_TX_RF_MATCH_PBUS_1_2) || defined(LIVE_TX_RF_MATCH_TXIQ15) || \
    defined(LIVE_TX_RF_MATCH_TXIQ16) || defined(LIVE_TX_RF_MATCH_TXIQ17) || defined(LIVE_TX_RF_MATCH_TXIQ_MMIO))
#error TX RF calibration overrides require LIVE_TX_RF_BENCH=1
#endif

extern "C" {
uint8_t rom_i2c_readReg(uint8_t, uint8_t, uint8_t);
void rom_i2c_writeReg(uint8_t, uint8_t, uint8_t, uint8_t);
#if !LIVE_USE_SDK_RF
void rom_i2c_writeReg_Mask(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t);
#endif
void rom_pbus_debugmode();
void rom_pbus_force_test(uint32_t, uint32_t, uint32_t);
#if LIVE_RX_IQ_PROBE || LIVE_TX_RF_BENCH || LIVE_USE_SDK_RF
uint32_t rom_pbus_rd(uint32_t, uint32_t);
#endif
void rom_pbus_xpd_rx_off(uint32_t);
void rom_pbus_xpd_rx_on();
void rom_pbus_xpd_tx_off();
void rom_pbus_workmode();
void rom_chip_v5_tx_init();
void rom_chip_v5_rx_init();
void rom_rfpll_reset();
void rom_restart_cal();
void rom_rfpll_set_freq(uint32_t, uint32_t, int32_t, uint8_t *);
void rom_write_rfpll_sdm(const uint8_t *);
void rom_set_txclk_en(int);
void rom_set_rxclk_en(int);
uint8_t rom_set_ana_inf_tx_scale(uint8_t);
}

namespace LivePlatform {
namespace {
constexpr uint32_t CpuClock = 0x3ff00014u;
constexpr uint32_t UartDivider = 0x60000014u;
constexpr uint32_t UartDividerMask = 0xfffffu;
constexpr uint32_t UartStatus = 0x6000001cu;
constexpr uint32_t Frc2Count = 0x60000624u;
constexpr uint32_t Frc2Control = 0x60000628u;
constexpr uint32_t QuartzControl = 0x6000036cu;
constexpr uint32_t QuartzResult = 0x60000370u;
constexpr uint32_t RtcCount = 0x6000071cu;
constexpr uint32_t PbusCommand = 0x60000594u;
constexpr uint32_t PbusStatus = 0x600005a0u;
constexpr uint16_t RxRfGainWords[] = {0, 0x40u, 0x60u, 0x70u, 0x78u, 0x7cu, 0x7fu};
static_assert(LIVE_RX_RF_GAIN >= 0 && LIVE_RX_RF_GAIN <= 6);
constexpr uint32_t Tone3 = 0x600005c4u;
constexpr uint32_t RxControl = 0x60009b08u;
constexpr uint32_t IqControl = 0x6000057cu;
constexpr uint32_t IqConfigMask = 0xfffa0001u;
constexpr uint32_t IqDone = 0x80000000u;
constexpr uint32_t RxStop = 0x08000000u;
constexpr uint32_t ToneFields = 0x7ffffu;
constexpr uint32_t QuartzReady = 0x80000000u;
constexpr uint32_t QuartzPeriods = 1000u;
constexpr uint8_t StockPll = 0x88u;
constexpr uint8_t BoostPll = 0xc8u;

struct State {
    Clock clock;
    uint32_t dport;
    uint32_t fastBaud;
    uint32_t rxStockDivider;
    uint32_t rxSdm;
    bool booted;
    bool rfPowered;
    bool armed;
    bool boosted;
    bool receiving;
    bool rxBoosted;
};

State state;

#if !LIVE_USE_SDK_RF && defined(LIVE_TX_V2_CAP_MAC_SUFFIX)
constexpr uint32_t ChipMac0 = 0x3ff00050u;
constexpr uint32_t ChipMac1 = 0x3ff00054u;
constexpr uint32_t ChipMac3 = 0x3ff0005cu;
constexpr uint8_t TxCapBlock = 107;
constexpr uint8_t TxCapHost = 2;
static_assert(LIVE_TX_V2_CAP_MAC_OUI <= 0xffffffu && LIVE_TX_V2_CAP_MAC_SUFFIX <= 0xffffffu);
static_assert(LIVE_TX_V2_CAP1 <= 255u && LIVE_TX_V2_CAP2 <= 255u);
uint8_t savedTxCap1, savedTxCap2;
bool v2TxCapActive;

bool applyV2TxCap() {
    const uint32_t suffix = ((read32(ChipMac1) & 0xffffu) << 8) | (read32(ChipMac0) >> 24);
    // The values are an RF calibration from this module's V2, keyed to its eFuse MAC.
    if ((read32(ChipMac3) & 0xffffffu) != LIVE_TX_V2_CAP_MAC_OUI || suffix != LIVE_TX_V2_CAP_MAC_SUFFIX)
        return true;
    savedTxCap1 = rom_i2c_readReg(TxCapBlock, TxCapHost, 1);
    savedTxCap2 = rom_i2c_readReg(TxCapBlock, TxCapHost, 2);
    v2TxCapActive = true;
    rom_i2c_writeReg(TxCapBlock, TxCapHost, 1, LIVE_TX_V2_CAP1);
    rom_i2c_writeReg(TxCapBlock, TxCapHost, 2, LIVE_TX_V2_CAP2);
    return rom_i2c_readReg(TxCapBlock, TxCapHost, 1) == LIVE_TX_V2_CAP1 &&
           rom_i2c_readReg(TxCapBlock, TxCapHost, 2) == LIVE_TX_V2_CAP2;
}

bool restoreV2TxCap() {
    if (!v2TxCapActive) return true;
    v2TxCapActive = false;
    rom_i2c_writeReg(TxCapBlock, TxCapHost, 2, savedTxCap2);
    rom_i2c_writeReg(TxCapBlock, TxCapHost, 1, savedTxCap1);
    return rom_i2c_readReg(TxCapBlock, TxCapHost, 1) == savedTxCap1 &&
           rom_i2c_readReg(TxCapBlock, TxCapHost, 2) == savedTxCap2;
}
#endif

#if LIVE_TX_RF_BENCH
constexpr uint32_t TxIqCorrection = 0x60009860u;
constexpr uint32_t TxIqCorrectionMask = 0x1ffc0000u;
TxRfSnapshot txRfSnapshots[2];
bool txRfSnapshotValid[2];

LIVE_CLOCK_CODE void captureTxRf(unsigned index) {
    auto &snap = txRfSnapshots[index];
    snap.clock = state.clock;
    snap.tone1 = read32(Tone1);
    snap.tone2 = read32(Tone2);
    snap.pbusCommand = read32(PbusCommand);
    snap.rxControl = read32(RxControl);
    snap.txiqMmio = read32(TxIqCorrection);
    snap.apwr = rom_i2c_readReg(119, 0, 9);
    snap.txcap1 = rom_i2c_readReg(107, 2, 1);
    snap.txcap2 = rom_i2c_readReg(107, 2, 2);
    snap.txiq15 = rom_i2c_readReg(119, 0, 15);
    snap.txiq16 = rom_i2c_readReg(119, 0, 16);
    snap.txiq17 = rom_i2c_readReg(119, 0, 17);
    snap.pbus01 = rom_pbus_rd(0, 1) & 0x1ffu;
    snap.pbus41 = rom_pbus_rd(4, 1) & 0x1ffu;
    snap.pbus02 = rom_pbus_rd(0, 2) & 0x1ffu;
    snap.pbus12 = rom_pbus_rd(1, 2) & 0x1ffu;
    snap.pbus21 = rom_pbus_rd(2, 1) & 0x1ffu;
    snap.pbus71 = rom_pbus_rd(7, 1) & 0x1ffu;
    snap.pbus11 = rom_pbus_rd(1, 1) & 0x1ffu;
    snap.pbus61 = rom_pbus_rd(6, 1) & 0x1ffu;
    write32(PbusCommand, snap.pbusCommand & ~2u);
    barrier();
    snap.locked = rfLocked();
    txRfSnapshotValid[index] = true;
}
#endif

#if LIVE_USE_SDK_RF
constexpr uint32_t SdkMacEnable = 0x3ff20c18u;
constexpr uint32_t UartInterruptEnable = 0x6000000cu;
constexpr uint32_t UartInterruptClear = 0x60000010u;
constexpr uint32_t Frc2ClockMask = 0x8cu;
constexpr uint32_t SdkBbpllCalibration = 0x60000d40u;
constexpr uint32_t SdkBbpllCalibrationMask = 0x0cu;
constexpr uint32_t SdkBbpllBoostCalibration = 0x08u;

struct SdkRfState {
    uint32_t tone1, tone2, tone3, pbusCommand, rxControl;
    uint16_t pbus2, pbus7, pbus1, pbus6;
    uint8_t analogScale;
    bool saved;
};

SdkRfState sdkRf;
uint32_t sdkProcessorStatus;
uint32_t sdkMacEnable;
uint32_t sdkStockCalibration;
bool sdkExclusive;
bool sdkPhyReady;
bool sdkCalibrationSaved;
Clock sdkBoostMeasurement;

struct RawRfState {
    uint32_t layout;
    uint16_t path, coarse, fine;
    bool saved;
};
RawRfState rawRf;
constexpr uint32_t RawLayout = 0x3ff20e4cu;
bool permanent320;
TuneDiagnostics tuneDiagnostics;
uint32_t calibratedBaseMHz, calibratedLoHz, qualifiedSdm, qualifiedLoHz;
uint8_t vcoSeedByChannel[13];
constexpr uint8_t DefaultVcoSeed = 0x60u;

bool goodClock(Clock clock, bool boosted);
bool gatesClosed();

void disableSdkUart() {
    ETS_UART_INTR_DISABLE();
    write32(UartInterruptEnable, 0);
    write32(UartInterruptClear, 0x1ffu);
    barrier();
}

LIVE_CLOCK_CODE bool sdkClockProfile(uint8_t divider) {
    const uint32_t calibration = read32(SdkBbpllCalibration) & SdkBbpllCalibrationMask;
    const bool calibrationMatches = divider == BoostPll ? sdkCalibrationSaved && calibration == SdkBbpllBoostCalibration :
        !sdkCalibrationSaved || calibration == sdkStockCalibration;
    return (read32(Frc2Control) & Frc2ClockMask) == 0x88u &&
        read32(CpuClock) == (state.dport | 1u) && rom_i2c_readReg(103, 4, 1) == divider &&
        rom_i2c_readReg(103, 4, 2) == 0x91u && calibrationMatches;
}

LIVE_CLOCK_CODE void sdkWriteCalibration(uint32_t calibration) {
    const uint32_t current = read32(SdkBbpllCalibration);
    write32(SdkBbpllCalibration, (current & ~SdkBbpllCalibrationMask) | calibration);
    __asm__ volatile("memw\n\tisync" ::: "memory");
}

LIVE_CLOCK_CODE bool sdkPrepareBoost() {
    if (!sdkExclusive || !sdkClockProfile(StockPll) || !gatesClosed() || !rfLocked()) return false;
    sdkStockCalibration = read32(SdkBbpllCalibration) & SdkBbpllCalibrationMask;
    sdkCalibrationSaved = true;
    sdkWriteCalibration(SdkBbpllBoostCalibration);
    return (read32(SdkBbpllCalibration) & SdkBbpllCalibrationMask) == SdkBbpllBoostCalibration &&
        gatesClosed() && rfLocked();
}

bool sdkPhyOff() {
    sdkPhyReady = false;
    return WiFi.mode(WIFI_OFF);
}

bool sdkStartPhy() {
    if (sdkPhyReady) return true;
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    wifi_station_set_auto_connect(0);
    if (!WiFi.mode(WIFI_STA)) return false;
    wifi_station_set_auto_connect(0);
    wifi_station_set_reconnect_policy(false);
    wifi_station_disconnect();
    if (!wifi_set_sleep_type(NONE_SLEEP_T)) return false;
    // WiFi.mode waits for the SDK's mode transition. Yield once for the
    // station callbacks, then qualify the PHY in sdkTune before handing it off.
    delay(0);
    sdkPhyReady = wifi_get_opmode() == STATION_MODE && WiFi.status() != WL_CONNECTED;
    return sdkPhyReady;
}

bool sdkTune(uint32_t loHz) {
    const int64_t channelFromHz = (int64_t(loHz) - 2407000000LL + 2500000LL) / 5000000LL;
    const uint8_t channel = channelFromHz < 1 ? 1 : channelFromHz > 13 ? 13 : channelFromHz;
    const int mhz = 2407 + 5 * channel;
    const int64_t deltaHz = loHz - int64_t(mhz) * 1000000;
    const int offset = (deltaHz * 1024 + (deltaHz < 0 ? -500000 : 500000)) / 1000000;
    if (!sdkStartPhy() || !wifi_set_channel(channel)) return false;
    delay(40);
    if (wifi_get_channel() != channel || WiFi.status() == WL_CONNECTED) return false;
    set_rf_freq_offset(chip6_phy_init_ctrl[1], mhz, offset);
    return rfLocked();
}

void beginSdkExclusive() {
    ESP.wdtFeed();
    ESP.wdtDisable();
    disableSdkUart();
    sdkProcessorStatus = xt_rsil(15);
    sdkMacEnable = read32(SdkMacEnable);
    write32(SdkMacEnable, 0);
    barrier();
    sdkCalibrationSaved = false;
    sdkExclusive = true;
}

LIVE_CLOCK_CODE void endSdkExclusive() {
    if (!sdkExclusive) return;
    const bool restored = !state.boosted && !state.rxBoosted && sdkClockProfile(StockPll) && gatesClosed();
    if (restored && (!sdkCalibrationSaved || !goodClock(state.clock, false))) {
        measureClock();
        state.clock = measureClock();
    }
    if (!restored || !goodClock(state.clock, false)) {
        // Keep the SDK stopped until the hardware watchdog resets the chip.
        for (;;) __asm__ volatile("nop");
    }
    write32(SdkMacEnable, sdkMacEnable);
    barrier();
    sdkCalibrationSaved = false;
    sdkExclusive = false;
    xt_wsr_ps(sdkProcessorStatus);
    ESP.wdtEnable(0);
    ESP.wdtFeed();
}

LIVE_CLOCK_CODE void saveSdkRf() {
    sdkRf = {read32(Tone1), read32(Tone2), read32(Tone3), read32(PbusCommand), read32(RxControl),
        uint16_t(rom_pbus_rd(2, 1) & 0x1ffu), uint16_t(rom_pbus_rd(7, 1) & 0x1ffu),
        uint16_t(rom_pbus_rd(1, 1) & 0x1ffu), uint16_t(rom_pbus_rd(6, 1) & 0x1ffu),
        rom_i2c_readReg(119, 0, 9), true};
}
#endif

LIVE_CLOCK_CODE void waitUs(uint32_t microseconds) {
    const uint32_t count = ((state.clock.cpuKHz + 500u) / 1000u) * microseconds;
    const uint32_t begin = cycles();
    while (cycles() - begin < count) feed();
}

LIVE_CLOCK_CODE bool goodClock(Clock clock, bool boosted) {
    const uint32_t cpu = boosted ? 320000u : 160000u;
    const uint32_t bus = boosted ? 160000u : 80000u;
    return clock.cpuKHz >= cpu - 3000u && clock.cpuKHz <= cpu + 3000u &&
           clock.busKHz >= bus - 1600u && clock.busKHz <= bus + 1600u;
}

LIVE_CLOCK_CODE void profile(uint8_t divider) {
    rom_i2c_writeReg(103, 4, 1, divider);
    rom_i2c_writeReg(103, 4, 2, 0x91u);
    write32(CpuClock, state.dport | 1u);
    __asm__ volatile("memw\n\tisync" ::: "memory");
}

LIVE_CLOCK_CODE void restoreStockProfile() {
    write32(CpuClock, state.dport & ~1u);
    __asm__ volatile("memw\n\tisync" ::: "memory");
#if LIVE_USE_SDK_RF
    if (sdkCalibrationSaved) {
        // Select the stock divisors with CPU2X clear before restoring SDK calibration.
        rom_i2c_writeReg(103, 4, 1, StockPll);
        rom_i2c_writeReg(103, 4, 2, 0x91u);
        sdkWriteCalibration(sdkStockCalibration);
    }
#endif
    profile(StockPll);
}

LIVE_CLOCK_CODE bool gatesClosed() {
    return ((read32(Tone1) | read32(Tone2) | read32(Tone3)) & ToneGate) == 0;
}

// v6 sequence for powering the RF blocks, verified by the no-SDK CW bench.
void coldRf() {
    write32(0x3ff00018u, read32(0x3ff00018u) | 0xffff0000u);
    write32(0x60000700u, 0x0019c06au);
    write32(0x60000710u, 0xf0000000u);
    write32(0x600005e8u, read32(0x600005e8u) & 0xf67fffffu);
    write32(0x60000710u, read32(0x60000710u) | 0x02000000u);
    barrier();
    rom_i2c_writeReg(106, 2, 0, 39);
    write32(0x60000710u, read32(0x60000710u) | 0x30000000u);
    write32(PbusStatus, (read32(PbusStatus) & 0xe0ffffffu) | 0x1c000000u);
    write32(0x60000598u, (read32(0x60000598u) & 0xcfffffffu) | 0x10000000u);
    write32(0x3ff20c70u, read32(0x3ff20c70u) & ~2u);
    barrier();
    waitUs(2);
    write32(0x60000710u, read32(0x60000710u) | 0x0c000000u);
    barrier();
    rom_pbus_debugmode();
    rom_pbus_force_test(2, 1, 129);
    rom_pbus_xpd_tx_off();
    rom_i2c_writeReg(106, 2, 0, 36);
    rom_i2c_writeReg(106, 2, 0, 37);
    rom_pbus_workmode();
    write32(0x60000d40u, (read32(0x60000d40u) & 0xfffff9ffu) | 0x400u);
    barrier();
    rom_i2c_writeReg(98, 1, 0, 40);
    state.rfPowered = true;
}

static LIVE_CLOCK_CODE __attribute__((noinline)) uint32_t readTuneSdm() {
    return (uint32_t(rom_i2c_readReg(99, 0, 3)) << 16) |
           (uint32_t(rom_i2c_readReg(99, 0, 4)) << 8) | rom_i2c_readReg(99, 0, 5);
}

static LIVE_CLOCK_CODE __attribute__((noinline)) bool tryWarmSdm(const uint8_t *sdm) {
    constexpr uint32_t MaxWarmOffset = 500000u;
    const uint32_t lo = tuneDiagnostics.loHz;
    const uint32_t distance = lo > calibratedLoHz ? lo - calibratedLoHz : calibratedLoHz - lo;
    if (!calibratedLoHz || tuneDiagnostics.baseMHz != calibratedBaseMHz || distance > MaxWarmOffset ||
        !rfLocked() || !gatesClosed() || readTuneSdm() != qualifiedSdm) return false;

    tuneDiagnostics.warmTried = true;
    if (qualifiedSdm != tuneDiagnostics.expectedSdm) rom_write_rfpll_sdm(sdm);
    waitUs(250u);
    unsigned stable = 0;
    while (stable < 3u && rfLocked() && gatesClosed() && readTuneSdm() == tuneDiagnostics.expectedSdm) {
        ++stable;
        waitUs(20u);
    }
    if (stable == 3u && rfLocked() && gatesClosed()) {
        tuneDiagnostics.warmUsed = true;
        tuneDiagnostics.locked = true;
        qualifiedSdm = tuneDiagnostics.actualSdm = tuneDiagnostics.expectedSdm;
        qualifiedLoHz = lo;
        return true;
    }
    const uint8_t prior[3] = {uint8_t(qualifiedSdm >> 16), uint8_t(qualifiedSdm >> 8), uint8_t(qualifiedSdm)};
    rom_write_rfpll_sdm(prior);
    waitUs(250u);
    return false;
}

static LIVE_CLOCK_CODE __attribute__((noinline)) bool holdRfCalibration(const uint8_t *sdm) {
    constexpr uint32_t Calibration = 0x600005c8u, CalibrationGates = 0x00f00000u;
    const uint32_t old = read32(Calibration);
    write32(Calibration, old | CalibrationGates);
    barrier();
    ++tuneDiagnostics.calibrationRestarts;
    rom_i2c_writeReg(98, 1, 1, tuneDiagnostics.vcoSeed);
    rom_rfpll_reset();
    rom_write_rfpll_sdm(sdm);
    rom_restart_cal();

    const uint32_t started = cycles();
    const uint32_t deadlineCycles = state.clock.cpuKHz * 8u;
    bool locked = false;
    do {
        if (!gatesClosed()) break;
        locked = rfLocked();
        if (locked) break;
        waitUs(20u);
    } while (cycles() - started < deadlineCycles);
    tuneDiagnostics.calibrationUs += (cycles() - started) / (state.clock.cpuKHz / 1000u);
    tuneDiagnostics.lockedWhileCalibrating |= locked;
    write32(Calibration, old);
    barrier();
    if (locked) waitUs(60u);
    return locked && rfLocked() && gatesClosed();
}

static LIVE_CLOCK_CODE __attribute__((noinline)) bool programTune(uint32_t loHz, bool allowWarm) {
    tuneDiagnostics = {};
    tuneDiagnostics.loHz = loHz;
    tuneDiagnostics.crystal = chip6_phy_init_ctrl[1];
    if (!sdkExclusive || tuneDiagnostics.crystal > 2u || !gatesClosed()) {
        tuneDiagnostics.fault = 1;
        return false;
    }
    const int64_t channelFromHz = (int64_t(loHz) - 2407000000LL + 2500000LL) / 5000000LL;
    const uint8_t channel = channelFromHz < 1 ? 1 : channelFromHz > 13 ? 13 : channelFromHz;
    const int mhz = 2407 + 5 * int(channel);
    const int64_t delta = loHz - int64_t(mhz) * 1000000;
    const int offset = (delta * 1024 + (delta < 0 ? -500000 : 500000)) / 1000000;
    tuneDiagnostics.baseMHz = mhz;
    tuneDiagnostics.offsetQ10 = offset;

    uint8_t sdm[3];
    ram_rfpll_set_freq(mhz, tuneDiagnostics.crystal, offset, sdm);
    tuneDiagnostics.expectedSdm = (uint32_t(sdm[0]) << 16) | (uint32_t(sdm[1]) << 8) | sdm[2];
    if (allowWarm && tryWarmSdm(sdm)) return true;
    // A failed full retune leaves no qualified VCO anchor for a warm write.
    calibratedLoHz = 0;
    uint8_t &cachedSeed = vcoSeedByChannel[channel - 1u];
    for (unsigned attempt = 0; attempt < 3u; ++attempt) {
        // This synchronous SDK PHY path runs with the MAC and scheduler
        // excluded. Keep the BBPLL and UART clock at 320 across attempts.
        ++tuneDiagnostics.attempts;
        tuneDiagnostics.vcoSeed = attempt == 0 && cachedSeed ? cachedSeed : DefaultVcoSeed;
        rom_i2c_writeReg(98, 1, 1, tuneDiagnostics.vcoSeed);
        set_rf_freq_offset(tuneDiagnostics.crystal, mhz, offset);
        tuneDiagnostics.actualSdm = readTuneSdm();
        tuneDiagnostics.locked = rfLocked();
        if (!tuneDiagnostics.locked && tuneDiagnostics.actualSdm == tuneDiagnostics.expectedSdm &&
            gatesClosed()) {
            tuneDiagnostics.locked = holdRfCalibration(sdm);
            tuneDiagnostics.actualSdm = readTuneSdm();
        }
        if (!gatesClosed()) {
            tuneDiagnostics.fault = 5;
            return false;
        }
        if (!tuneDiagnostics.locked) tuneDiagnostics.fault = 2;
        else if (tuneDiagnostics.expectedSdm != tuneDiagnostics.actualSdm) tuneDiagnostics.fault = 3;
        else {
            tuneDiagnostics.fault = 0;
            calibratedBaseMHz = mhz;
            calibratedLoHz = loHz;
            qualifiedLoHz = loHz;
            qualifiedSdm = tuneDiagnostics.actualSdm;
            tuneDiagnostics.vcoResult = rom_i2c_readReg(98, 1, 5);
            if (tuneDiagnostics.vcoResult) cachedSeed = tuneDiagnostics.vcoResult;
            return true;
        }
        waitUs(500u);
    }
    return false;
}

LIVE_CLOCK_CODE __attribute__((noinline)) bool tune(uint32_t loHz) {
    const uint32_t rollbackLo = qualifiedLoHz;
    const uint32_t rollbackAnchor = calibratedLoHz;
    if (programTune(loHz, true)) return true;
    if (!rollbackLo || rollbackLo == loHz || !gatesClosed()) return false;

    // Recover the previously verified RF frequency using that band's cached
    // calibration seed. Keep rejection and recovery separate in the log and
    // never acknowledge the requested frequency if only rollback locked.
    const TuneDiagnostics failed = tuneDiagnostics;
    uint32_t recoveryLo = rollbackLo;
    bool recovered = programTune(recoveryLo, false);
    // A warm-written LO may be harder to calibrate directly. The preceding
    // full calibration point can restore the usable analogue band instead.
    if (!recovered && rollbackAnchor && rollbackAnchor != rollbackLo && rollbackAnchor != loHz && gatesClosed()) {
        recoveryLo = rollbackAnchor;
        recovered = programTune(recoveryLo, false);
    }
    tuneDiagnostics = failed;
    tuneDiagnostics.rollbackLoHz = recoveryLo;
    tuneDiagnostics.rollbackSdm = readTuneSdm();
    tuneDiagnostics.rollbackLocked = recovered;
    return false;
}

LIVE_CLOCK_CODE bool pbusWrite(uint8_t select, uint16_t value, uint8_t bank = 1) {
    const uint32_t command = (read32(PbusCommand) & 0xffff0001u) |
        (uint32_t(bank) << 14) | (uint32_t(value) << 5) | (uint32_t(select) << 2) | 2u;
    write32(PbusCommand, command);
    barrier();
    const uint32_t start = cycles();
    const uint32_t timeout = state.clock.cpuKHz * 2u;
    while (read32(PbusStatus) & 0x80000000u) {
        if (cycles() - start >= timeout) break;
        feed();
    }
    const bool good = !(read32(PbusStatus) & 0x80000000u);
    write32(PbusCommand, command & ~2u);
    barrier();
    return good;
}

#if LIVE_TX_RF_BENCH
struct TxI2cMatch {
    uint8_t block, host, reg, mask, value;
};

constexpr TxI2cMatch TxI2cMatches[] = {
#ifdef LIVE_TX_RF_MATCH_TXCAP1
    {107, 2, 1, 0xff, LIVE_TX_RF_MATCH_TXCAP1},
#endif
#ifdef LIVE_TX_RF_MATCH_TXCAP2
    {107, 2, 2, 0xff, LIVE_TX_RF_MATCH_TXCAP2},
#endif
#ifdef LIVE_TX_RF_MATCH_APWR_REG
    {119, 0, 9, 0xff, LIVE_TX_RF_MATCH_APWR_REG},
#endif
#ifdef LIVE_TX_RF_MATCH_TXIQ15
    {119, 0, 15, 0x40, LIVE_TX_RF_MATCH_TXIQ15},
#endif
#ifdef LIVE_TX_RF_MATCH_TXIQ16
    {119, 0, 16, 0xf9, LIVE_TX_RF_MATCH_TXIQ16},
#endif
#ifdef LIVE_TX_RF_MATCH_TXIQ17
    {119, 0, 17, 0x3f, LIVE_TX_RF_MATCH_TXIQ17},
#endif
    {},
};

struct TxPbusMatch {
    uint8_t selector, bank;
    uint16_t value;
};

constexpr TxPbusMatch TxPbusMatches[] = {
#ifdef LIVE_TX_RF_MATCH_PBUS_0_1
    {0, 1, LIVE_TX_RF_MATCH_PBUS_0_1},
#endif
#ifdef LIVE_TX_RF_MATCH_PBUS_4_1
    {4, 1, LIVE_TX_RF_MATCH_PBUS_4_1},
#endif
#ifdef LIVE_TX_RF_MATCH_PBUS_0_2
    {0, 2, LIVE_TX_RF_MATCH_PBUS_0_2},
#endif
#ifdef LIVE_TX_RF_MATCH_PBUS_1_2
    {1, 2, LIVE_TX_RF_MATCH_PBUS_1_2},
#endif
    {},
};

constexpr unsigned TxI2cMatchCount = sizeof(TxI2cMatches) / sizeof(TxI2cMatches[0]) - 1;
constexpr unsigned TxPbusMatchCount = sizeof(TxPbusMatches) / sizeof(TxPbusMatches[0]) - 1;
static_assert([] {
    for (const auto &entry : TxPbusMatches) if (entry.value > 0x1ffu) return false;
    return true;
}(), "PBUS calibration values must fit the nine-bit word");

#ifdef LIVE_TX_RF_MATCH_TXIQ_MMIO
constexpr uint32_t TxIqMatchMmio = LIVE_TX_RF_MATCH_TXIQ_MMIO;
constexpr bool TxIqMatchesMmio = true;
#else
constexpr bool TxIqMatchesMmio = false;
constexpr uint32_t TxIqMatchMmio = 0;
#endif
constexpr bool TxRfMatchConfigured = TxI2cMatchCount || TxPbusMatchCount || TxIqMatchesMmio;

struct TxRfMatchState {
    uint8_t i2c[TxI2cMatchCount + 1];
    uint16_t pbus[TxPbusMatchCount + 1];
    uint32_t txiqMmio;
    bool active;
};

TxRfMatchState txRfMatch;

bool applyTxRfMatch() {
    bool matched = true;
    const uint32_t pbus = read32(PbusCommand);
    for (unsigned n = 0; n < TxPbusMatchCount; ++n) {
        const auto &entry = TxPbusMatches[n];
        txRfMatch.pbus[n] = rom_pbus_rd(entry.selector, entry.bank) & 0x1ffu;
    }
    write32(PbusCommand, pbus & ~2u);
    barrier();
    txRfMatch.active = true;
    for (unsigned n = 0; n < TxI2cMatchCount; ++n) {
        const auto &entry = TxI2cMatches[n];
        const uint8_t previous = rom_i2c_readReg(entry.block, entry.host, entry.reg);
        txRfMatch.i2c[n] = previous;
        const uint8_t next = (previous & ~entry.mask) | (entry.value & entry.mask);
        rom_i2c_writeReg(entry.block, entry.host, entry.reg, next);
        matched = ((rom_i2c_readReg(entry.block, entry.host, entry.reg) ^ next) & entry.mask) == 0 && matched;
    }
    for (unsigned n = 0; n < TxPbusMatchCount; ++n) {
        const auto &entry = TxPbusMatches[n];
        matched = pbusWrite(entry.selector, entry.value, entry.bank) && matched;
    }
    for (unsigned n = 0; n < TxPbusMatchCount; ++n) {
        const auto &entry = TxPbusMatches[n];
        matched = (rom_pbus_rd(entry.selector, entry.bank) & 0x1ffu) == entry.value && matched;
    }
    if (TxPbusMatchCount) write32(PbusCommand, pbus & ~2u);
    if constexpr (TxIqMatchesMmio) {
        txRfMatch.txiqMmio = read32(TxIqCorrection);
        const uint32_t next = (txRfMatch.txiqMmio & ~TxIqCorrectionMask) | (TxIqMatchMmio & TxIqCorrectionMask);
        write32(TxIqCorrection, next);
        barrier();
        matched = (read32(TxIqCorrection) & TxIqCorrectionMask) == (next & TxIqCorrectionMask) && matched;
    }
    barrier();
    return matched;
}

LIVE_CLOCK_CODE bool restoreTxRfMatch() {
    if (!txRfMatch.active) return true;
    bool restored = true;
    if constexpr (TxIqMatchesMmio) {
        const uint32_t current = read32(TxIqCorrection);
        const uint32_t previous = (current & ~TxIqCorrectionMask) | (txRfMatch.txiqMmio & TxIqCorrectionMask);
        write32(TxIqCorrection, previous);
        barrier();
        restored = ((read32(TxIqCorrection) ^ previous) & TxIqCorrectionMask) == 0;
    }
    for (unsigned n = 0; n < TxPbusMatchCount; ++n) {
        const auto &entry = TxPbusMatches[n];
        restored = pbusWrite(entry.selector, txRfMatch.pbus[n], entry.bank) && restored;
    }
    for (unsigned n = 0; n < TxI2cMatchCount; ++n) {
        const auto &entry = TxI2cMatches[n];
        const uint8_t current = rom_i2c_readReg(entry.block, entry.host, entry.reg);
        const uint8_t previous = (current & ~entry.mask) | (txRfMatch.i2c[n] & entry.mask);
        rom_i2c_writeReg(entry.block, entry.host, entry.reg, previous);
        restored = ((rom_i2c_readReg(entry.block, entry.host, entry.reg) ^ previous) & entry.mask) == 0 && restored;
    }
    txRfMatch.active = false;
    return restored;
}
#endif

LIVE_CLOCK_CODE void powerOffTx() {
    gateOff();
    if (!state.rfPowered) return;
#if !LIVE_USE_SDK_RF && defined(LIVE_TX_V2_CAP_MAC_SUFFIX)
    if (!restoreV2TxCap()) state.booted = false;
#endif
#if LIVE_TX_RF_BENCH
    const bool matchRestored = !TxRfMatchConfigured || restoreTxRfMatch();
    if (!matchRestored) state.booted = false;
#endif
    rom_set_txclk_en(0);
#if LIVE_USE_SDK_RF
    bool restored = sdkRf.saved;
#if LIVE_TX_RF_BENCH
    restored = restored && matchRestored;
#endif
    if (sdkRf.saved) {
        write32(PbusCommand, read32(PbusCommand) | 1u);
        barrier();
        restored = pbusWrite(6, sdkRf.pbus6) && restored;
        restored = pbusWrite(1, sdkRf.pbus1) && restored;
        restored = pbusWrite(7, sdkRf.pbus7) && restored;
        restored = pbusWrite(2, sdkRf.pbus2) && restored;
        rom_i2c_writeReg(119, 0, 9, sdkRf.analogScale);
        write32(Tone1, sdkRf.tone1 & ~ToneGate);
        write32(Tone2, sdkRf.tone2 & ~ToneGate);
        write32(Tone3, sdkRf.tone3 & ~ToneGate);
        barrier();
        write32(RxControl, sdkRf.rxControl);
        write32(PbusCommand, sdkRf.pbusCommand & ~2u);
        barrier();
        sdkRf.saved = false;
    }
#else
    rom_pbus_xpd_tx_off();
    rom_pbus_workmode();
#endif
    state.rfPowered = false;
    state.armed = false;
#if LIVE_USE_SDK_RF
    // Permanent rear retains the SDK radio's exclusive owner across sessions.
    if (!restored) state.booted = false;
#endif
}

LIVE_CLOCK_CODE void stopIq() {
    write32(IqControl, (read32(IqControl) & IqConfigMask & ~(IqDone | 1u)) | 0x1000u);
    barrier();
}

LIVE_CLOCK_CODE bool probeIq(uint32_t timeoutCycles = 0) {
    const uint32_t estimator = (read32(IqControl) & (IqConfigMask & ~IqDone)) | (31u << 2) | 1u;
    write32(IqControl, estimator);
    barrier();
    bool sawBusy = !(read32(IqControl) & IqDone);
    write32(IqControl, estimator | 2u);
    barrier();
    const uint32_t start = cycles();
    const uint32_t timeout = timeoutCycles ? timeoutCycles : state.clock.cpuKHz;
    bool done = false;
    while (cycles() - start < timeout) {
        if (!(read32(IqControl) & IqDone)) {
            sawBusy = true;
        } else if (sawBusy) {
            done = true;
            break;
        }
        feed();
    }
    stopIq();
    return done;
}

LIVE_CLOCK_CODE void restore160() {
    drainUart();
    restoreStockProfile();
    measureClock();
    state.clock = measureClock();
    state.boosted = false;
    // Use the stock nominal UART clock if quartz measurement itself has failed.
    setUartBaud(state.fastBaud, goodClock(state.clock, false) ? state.clock : Clock{160000, 80000});
}

LIVE_CLOCK_CODE uint32_t rfSdm() {
    const uint32_t upper = rom_i2c_readReg(99, 0, 3);
    const uint32_t middle = rom_i2c_readReg(99, 0, 4);
    return (upper << 16) | (middle << 8) | rom_i2c_readReg(99, 0, 5);
}

LIVE_CLOCK_CODE bool rxProfileMatches(uint8_t pll) {
#if LIVE_USE_SDK_RF
    return sdkClockProfile(pll);
#else
    return read32(CpuClock) == (state.dport | 1u) && (read32(Frc2Control) & 255u) == 0x88u &&
        rom_i2c_readReg(103, 4, 1) == pll && rom_i2c_readReg(103, 4, 2) == 0x91u;
#endif
}

LIVE_CLOCK_CODE bool rxUartMatches(uint32_t divider, Clock clock) {
    const uint64_t intended = uint64_t(divider) * state.fastBaud;
    const uint64_t bus = uint64_t(clock.busKHz) * 1000u;
    return state.fastBaud && divider >= 16 && (read32(UartDivider) & UartDividerMask) == divider &&
        bus * 100u >= intended * 98u && bus * 100u <= intended * 102u;
}

LIVE_CLOCK_CODE bool rxTxFifoDrained() {
    drainUart();
    return ((read32(UartStatus) >> 16) & 255u) == 0;
}

LIVE_CLOCK_CODE void powerOffRx() {
    stopIq();
    gateOff();
    rom_set_rxclk_en(0);
    rom_pbus_xpd_rx_off(0);
    rom_pbus_workmode();
    state.receiving = false;
    state.rfPowered = false;
#if LIVE_USE_SDK_RF
    endSdkExclusive();
#endif
}

LIVE_CLOCK_CODE bool restoreRxClock(Clock &clock) {
    clock = state.clock;
    if (!state.rxBoosted) return !state.boosted && goodClock(clock, false);

    stopIq();
    const bool drained = rxTxFifoDrained();
    restoreStockProfile();
    write32(UartDivider, state.rxStockDivider);
    barrier();
    state.rxBoosted = false;
    measureClock();
    state.clock = clock = measureClock();
    const bool verified = goodClock(clock, false) && rxProfileMatches(StockPll) &&
        rxUartMatches(state.rxStockDivider, clock);
    if (!verified) {
        state.booted = false;
        state.clock = clock = {};
    }
    return verified && drained;
}
} // namespace

namespace {
struct ClockTicks {
    uint32_t cpu, timer, quartz;
};

LIVE_CLOCK_CODE ClockTicks measureClockTicks(uint32_t periods, bool alignRtc = false) {
    write32(QuartzControl, periods);
    barrier();
    uint32_t rtcStart = read32(RtcCount);
    if (alignRtc) {
        // Start both RX windows at the same phase of the asynchronous RTC.
        const uint32_t origin = cycles();
        uint32_t next;
        do {
            next = read32(RtcCount);
        } while (next == rtcStart && cycles() - origin < 160000u);
        if (next == rtcStart) return {};
        rtcStart = next;
    }
    const uint32_t frcStart = read32(Frc2Count);
    const uint32_t cpuStart = cycles();
    write32(QuartzControl, QuartzReady | periods);
    barrier();

    ClockTicks result{};
    bool busy = false;
    while (cycles() - cpuStart < 8000000u) {
        const uint32_t quartz = read32(QuartzResult);
        if (!(quartz & QuartzReady)) {
            busy = true;
            continue;
        }
        if (!busy) continue;
        const uint32_t elapsedCpu = cycles() - cpuStart;
        const uint32_t elapsedFrc = read32(Frc2Count) - frcStart;
        const uint32_t elapsedRtc = read32(RtcCount) - rtcStart;
        const uint32_t quartzTicks = quartz & 0xfffffu;
        if (quartzTicks && elapsedRtc >= periods && elapsedRtc <= periods + 1)
            result = {elapsedCpu, elapsedFrc, quartzTicks};
        break;
    }
    write32(QuartzControl, periods);
    barrier();
    feed();
    return result;
}

LIVE_CLOCK_CODE Clock clockFromTicks(ClockTicks ticks) {
    if (!ticks.quartz) return {};
    return {uint32_t(uint64_t(ticks.cpu) * 26000u / ticks.quartz),
            uint32_t(uint64_t(ticks.timer) * 6656000u / ticks.quartz)};
}
} // namespace

LIVE_CLOCK_CODE Clock measureClock() {
    return clockFromTicks(measureClockTicks(QuartzPeriods));
}

LIVE_CLOCK_CODE void setUartBaud(uint32_t baud, Clock clock) {
    if (!baud || clock.busKHz < 20000u || clock.busKHz > 175000u) return;
    const uint32_t divider = (clock.busKHz * 1000u + baud / 2) / baud;
    if (divider < 16u || divider > 0xfffffu) return;
    write32(UartDivider, divider);
    barrier();
    state.fastBaud = baud;
}

LIVE_CLOCK_CODE void drainUart() {
    const uint32_t start = cycles();
    while (read32(UartStatus) >> 16 & 255u) {
        if (cycles() - start >= 6000000u) return;
        feed();
    }
    if (state.fastBaud) waitUs((10000000u + state.fastBaud - 1) / state.fastBaud);
}

static inline __attribute__((always_inline)) void writeTonePair(uint32_t first, uint32_t second) {
    __asm__ volatile("s32i %0,%2,0\n\ts32i %1,%2,4\n\tmemw" ::
                     "a"(first), "a"(second), "a"(Tone1) : "memory");
}

LIVE_CLOCK_CODE void gateOff() {
    writeTonePair(read32(Tone1) & ~ToneGate, read32(Tone2) & ~ToneGate);
    write32(Tone3, read32(Tone3) & ~ToneGate);
    barrier();
}

LIVE_CLOCK_CODE bool rfLocked() { return bool(rom_i2c_readReg(98, 1, 7) & 0x80u); }

LIVE_CLOCK_CODE const TuneDiagnostics &lastTuneDiagnostics() { return tuneDiagnostics; }

bool boot160(Clock &clock) {
    gateOff();
    state.dport = read32(CpuClock);
#if LIVE_USE_SDK_RF
    system_set_os_print(0);
    disableSdkUart();
    timer1_disable();
    const uint32_t processorStatus = xt_rsil(15);
#else
    write32(Frc2Control, 0x88u);
    barrier();
    profile(StockPll);
#endif
    measureClock();
    clock = state.clock = measureClock();
#if LIVE_USE_SDK_RF
    xt_wsr_ps(processorStatus);
#endif
    setUartBaud(115200u, goodClock(clock, false) ? clock : Clock{160000, 80000});
#if LIVE_USE_SDK_RF
    state.booted = goodClock(clock, false) && gatesClosed() && sdkClockProfile(StockPll);
#else
    state.booted = goodClock(clock, false) && gatesClosed() &&
        read32(0x3fffc730u) == 0x3fffc734u && read32(0x3fffc7d0u) == 0x4000730cu;
#endif
    return state.booted;
}

static LIVE_CLOCK_CODE __attribute__((noinline)) bool qualifyPermanentClock(Clock &clock) {
    const ClockTicks shortWindow = measureClockTicks(QuartzPeriods / 4u, true);
    const ClockTicks longWindow = measureClockTicks(QuartzPeriods, true);
    if (!shortWindow.quartz || longWindow.quartz <= shortWindow.quartz ||
        longWindow.cpu <= shortWindow.cpu || longWindow.timer <= shortWindow.timer) return false;
    const Clock first = clockFromTicks(shortWindow), second = clockFromTicks(longWindow);
    const Clock corrected = clockFromTicks({longWindow.cpu - shortWindow.cpu,
                                           longWindow.timer - shortWindow.timer,
                                           longWindow.quartz - shortWindow.quartz});
    if (!goodClock(first, true) || !goodClock(second, true) || !goodClock(corrected, true) ||
        !sdkClockProfile(BoostPll) || !gatesClosed()) return false;
    state.clock = clock = corrected;
    setUartBaud(state.fastBaud, clock);
    return true;
}

LIVE_CLOCK_CODE __attribute__((noinline)) bool enterPermanent320(Clock &clock) {
    if (!state.booted || !goodClock(state.clock, false) || !sdkTune(2442004000u)) return false;
    for (unsigned attempt = 0; attempt < 3u; ++attempt) {
        gateOff();
        drainUart();
        beginSdkExclusive();
        const uint32_t oldLayout = read32(RawLayout);
        const uint32_t oldPath = rom_pbus_rd(2, 1), oldCoarse = rom_pbus_rd(3, 1), oldFine = rom_pbus_rd(3, 2);
        // Apply the verified RAW gain18 profile with the SDK PHY still stock.
        ram_pbus_debugmode();
        rom_pbus_force_test(2, 1, 0x1c6u);
        rom_pbus_force_test(3, 1, 0);
        rom_pbus_force_test(3, 2, 6u);
        pbus_set_rxbbgain(18);
        write32(RawLayout, 0x03020100u);
        barrier();
        if (sdkPrepareBoost()) {
            profile(BoostPll);
            state.clock = {320000u, 160000u};
            setUartBaud(state.fastBaud, state.clock);
            waitUs(1000u);
            if (qualifyPermanentClock(clock) && rfLocked() && read32(RawLayout) == 0x03020100u &&
                rom_pbus_rd(2, 1) == 0x1c6u && rom_pbus_rd(3, 1) == 0x70u && rom_pbus_rd(3, 2) == 6u) {
                calibratedBaseMHz = 2442u;
                calibratedLoHz = 2442004000u;
                qualifiedLoHz = calibratedLoHz;
                qualifiedSdm = readTuneSdm();
                constexpr unsigned BootWifiChannel = 7u;
                vcoSeedByChannel[BootWifiChannel - 1u] = rom_i2c_readReg(98, 1, 5);
                permanent320 = true;
                return true;
            }
        }
        restore160();
        write32(RawLayout, oldLayout);
        rom_pbus_force_test(2, 1, oldPath);
        rom_pbus_force_test(3, 1, oldCoarse);
        rom_pbus_force_test(3, 2, oldFine);
        rom_pbus_workmode();
        barrier();
        endSdkExclusive();
        clock = state.clock;
        delay(50u + attempt * 25u);
    }
    return false;
}

LIVE_CLOCK_CODE __attribute__((noinline)) bool armTx(uint32_t loHz, uint8_t apwr, uint8_t digitalScale,
                                                      uint16_t centerK) {
    if (!state.booted || !permanent320 || state.armed || state.receiving || !goodClock(state.clock, true) ||
        loHz < 2400000000u || loHz > 2483500000u || centerK > 0x3ffu) return false;
#if LIVE_TX_RF_BENCH
    txRfSnapshotValid[0] = txRfSnapshotValid[1] = false;
#endif
    gateOff();
#if LIVE_USE_SDK_RF
    if (!sdkExclusive || !tune(loHz)) return false;
    saveSdkRf();
    state.rfPowered = true;
    digitalScale = 0;
#else
    coldRf();
    if (!tune(loHz)) {
        powerOffTx();
        return false;
    }
    rom_chip_v5_tx_init();
    rom_i2c_writeReg(107, 2, 1, 72);
    rom_chip_v5_rx_init();
    rom_i2c_writeReg(108, 2, 0, 21);
#endif
    write32(RxControl, read32(RxControl) | RxStop);
    write32(PbusCommand, read32(PbusCommand) | 1u);
    barrier();
    if (!pbusWrite(2, 1) || !pbusWrite(7, 95) || !pbusWrite(1, 127) || !pbusWrite(6, 127)) {
        tuneDiagnostics.fault = 4;
        powerOffTx();
        return false;
    }
    rom_set_ana_inf_tx_scale(apwr);
#if !LIVE_USE_SDK_RF && defined(LIVE_TX_V2_CAP_MAC_SUFFIX)
    if (!applyV2TxCap()) {
        powerOffTx();
        return false;
    }
#endif
#if LIVE_TX_RF_BENCH
    if (TxRfMatchConfigured && !applyTxRfMatch()) {
        powerOffTx();
        return false;
    }
#endif
    const uint32_t first = (read32(Tone1) & ~ToneFields) | uint32_t(digitalScale) << 10 | centerK;
    const uint32_t second = (read32(Tone2) & 0xf0000000u) | (first & 0x0fffffffu);
    writeTonePair(first, second);
    rom_set_txclk_en(1);
    barrier();
    state.armed = (read32(Tone1) & ToneFields) == (first & ToneFields) &&
        (read32(Tone2) & ToneFields) == (second & ToneFields) && gatesClosed() && rfLocked();
#if LIVE_TX_RF_BENCH
    if (state.armed) {
        captureTxRf(0);
        state.armed = txRfSnapshots[0].locked && gatesClosed();
    }
#endif
    if (!state.armed) powerOffTx();
    return state.armed;
}

LIVE_CLOCK_CODE bool boost320(Clock &clock) {
    if (state.armed && permanent320 && sdkExclusive && rfLocked() && qualifyPermanentClock(clock))
        return true;
    stopTx(clock);
    return false;
}

#if LIVE_TX_RF_BENCH
LIVE_CLOCK_CODE bool copyTxRfSnapshot(bool boosted, TxRfSnapshot &snapshot) {
    if (!txRfSnapshotValid[boosted]) return false;
    snapshot = txRfSnapshots[boosted];
    return true;
}
#endif

#if LIVE_USE_SDK_RF
Clock lastBoostMeasurement() { return sdkBoostMeasurement; }
#endif

LIVE_CLOCK_CODE void stopTx(Clock &clock) {
    if (!state.receiving) powerOffTx();
    clock = state.clock;
}

LIVE_CLOCK_CODE __attribute__((noinline)) bool armRawRx(uint32_t loHz, uint8_t gain) {
    if (!state.booted || !permanent320 || state.armed || state.receiving || !sdkExclusive ||
        !goodClock(state.clock, true) || gain > 29u || loHz < 2400000000u || loHz > 2483500000u)
    {
        tuneDiagnostics = {};
        tuneDiagnostics.loHz = loHz;
        tuneDiagnostics.fault = 1;
        return false;
    }
    gateOff();
    if (!tune(loHz)) return false;
    rawRf = {read32(RawLayout), uint16_t(rom_pbus_rd(2, 1)),
             uint16_t(rom_pbus_rd(3, 1)), uint16_t(rom_pbus_rd(3, 2)), true};
    state.receiving = true;
    constexpr uint16_t coarseByGain[] = {0, 0x40u, 0x60u, 0x70u, 0x78u};
    const uint32_t fine = 6u | (uint32_t(gain % 6u) << 3);
    rom_pbus_debugmode();
    rom_pbus_force_test(2, 1, 0x1c6u);
    rom_pbus_force_test(3, 1, coarseByGain[gain / 6u]);
    rom_pbus_force_test(3, 2, fine);
    write32(RawLayout, 0x03020100u);
    barrier();
    tuneDiagnostics.path = rom_pbus_rd(2, 1);
    tuneDiagnostics.coarse = rom_pbus_rd(3, 1);
    tuneDiagnostics.fine = rom_pbus_rd(3, 2);
    tuneDiagnostics.locked = rfLocked();
    if (!tuneDiagnostics.locked) tuneDiagnostics.fault = 2;
    else if (!gatesClosed()) tuneDiagnostics.fault = 5;
    else if (read32(RawLayout) != 0x03020100u || tuneDiagnostics.path != 0x1c6u ||
             tuneDiagnostics.coarse != coarseByGain[gain / 6u] || tuneDiagnostics.fine != fine)
        tuneDiagnostics.fault = 4;
    else return true;
    Clock ignored;
    stopRawRx(ignored);
    return false;
}

LIVE_CLOCK_CODE __attribute__((noinline)) bool boostRawRx320(Clock &clock) {
    return permanent320 && rawRf.saved && sdkExclusive && state.receiving && rfLocked() &&
           qualifyPermanentClock(clock);
}

LIVE_CLOCK_CODE __attribute__((noinline)) void stopRawRx(Clock &clock) {
    if (!rawRf.saved) {
        clock = state.clock;
        return;
    }
    write32(RawLayout, rawRf.layout);
    rom_pbus_debugmode();
    rom_pbus_force_test(2, 1, rawRf.path);
    rom_pbus_force_test(3, 1, rawRf.coarse);
    rom_pbus_force_test(3, 2, rawRf.fine);
    rom_pbus_workmode();
    barrier();
    state.receiving = false;
    rawRf.saved = false;
    clock = state.clock;
}

bool armRx(uint32_t loHz) {
    if (!state.booted || state.boosted || state.armed || state.receiving || !goodClock(state.clock, false) ||
        loHz < 2400000000u || loHz > 2483500000u) return false;
    gateOff();
#if LIVE_USE_SDK_RF
    if (!sdkPhyOff()) return false;
    beginSdkExclusive();
#endif
    coldRf();
    state.receiving = true;
    if (!tune(loHz)) {
        stopRx();
        return false;
    }
    rom_chip_v5_rx_init();
    rom_i2c_writeReg(108, 2, 0, 21);

    // Pulse the PHY v6 post-init RX control, then isolate the Wi-Fi packet path.
    constexpr uint32_t RxBasebandReset = 0x60009a34u;
    const uint32_t rxReset = read32(RxBasebandReset) & ~0x3ffu;
    write32(RxBasebandReset, rxReset | 0xf1u);
    write32(RxBasebandReset, rxReset | 0xf0u);
    barrier();
    waitUs(5);
    rom_pbus_debugmode();
    rom_pbus_xpd_tx_off();
    rom_set_txclk_en(0);
    rom_pbus_xpd_rx_on();
    rom_set_rxclk_en(1);
    barrier();

    // Keep the LNA path active and the VGA at 2.
    // The PBUS word is composite. Its numeric value is not a linear gain scale.
    const bool paths = pbusWrite(2, 0x1feu) && pbusWrite(3, RxRfGainWords[LIVE_RX_RF_GAIN]) && pbusWrite(3, 0x16u, 2);
    waitUs(200);
    if (!paths || !gatesClosed() || !rfLocked() || !probeIq()) {
        stopRx();
        return false;
    }
    return true;
}

#if LIVE_RX_IQ_PROBE
bool configureRxProbe(unsigned action, RxProbeControl &control) {
    if (!state.receiving || state.rxBoosted || action > 16u) return false;
    control = {};
    control.rxPath = uint16_t(rom_pbus_rd(2, 1) & 0x1ffu);
    if (!action) return true;
    if (action == 1u) {
        control.selector = 2;
        control.bank = 1;
        control.original = control.rxPath;
        control.applied = control.original & ~0x40u;
    } else if (action < 10u) {
        const unsigned offset = action - 2u;
        control.selector = 4u + ((offset >> 1) & 1u);
        control.bank = 1u + (offset >> 2);
        control.original = uint16_t(rom_pbus_rd(control.selector, control.bank) & 0x1ffu);
        const int32_t next = int32_t(control.original) + (offset & 1u ? 2 : -2);
        if (next < 0 || next > 511) return false;
        control.applied = uint16_t(next);
    } else {
        control.selector = 3;
        control.bank = 1;
        control.original = uint16_t(rom_pbus_rd(3, 1) & 0x1ffu);
        control.applied = RxRfGainWords[action - 10u];
    }
    if (!pbusWrite(control.selector, control.applied, control.bank) ||
        (rom_pbus_rd(control.selector, control.bank) & 0x1ffu) != control.applied) {
        restoreRxProbe(control);
        return false;
    }
    return true;
}

void restoreRxProbe(const RxProbeControl &control) {
    if (state.receiving && control.bank) pbusWrite(control.selector, control.original, control.bank);
}
#endif

LIVE_CLOCK_CODE bool boostRx320(Clock &clock) {
    clock = {};
    if (!state.booted || !state.receiving || state.armed || state.boosted) return false;
    if (state.rxBoosted) {
        if (goodClock(state.clock, true) && rxProfileMatches(BoostPll) && gatesClosed() &&
            rfLocked() && rfSdm() == state.rxSdm) {
            clock = state.clock;
            return true;
        }
        if (!restoreRx160(clock)) clock = {};
        return false;
    }
    if (!goodClock(state.clock, false) || !rxProfileMatches(StockPll) || !state.fastBaud ||
        !gatesClosed() || !rfLocked()) {
        powerOffRx();
        return false;
    }
    const uint32_t divider = (160000000u + state.fastBaud / 2u) / state.fastBaud;
    const uint32_t stockDivider = read32(UartDivider) & UartDividerMask;
    if (!rxUartMatches(stockDivider, state.clock)) {
        powerOffRx();
        return false;
    }
    clock = state.clock;
    if (divider < 16 || divider > UartDividerMask) return false;
    if (!rxTxFifoDrained() || (read32(UartStatus) & 255u)) return false;

    state.rxStockDivider = stockDivider;
    state.rxSdm = rfSdm();
    stopIq();
    // Preserve a command that arrived during the preflight. No RX FIFO flush.
    if (read32(UartStatus) & 255u) return false;
#if LIVE_USE_SDK_RF
    state.rxBoosted = true;
    if (!sdkPrepareBoost() || (read32(UartStatus) & 255u)) {
        if (!restoreRx160(clock)) clock = {};
        return false;
    }
#endif
    profile(BoostPll);
    write32(UartDivider, divider);
    barrier();
    state.rxBoosted = true;
    state.clock = {320000u, 160000u};
    waitUs(1000);
    // Use the difference between two quartz windows. The fixed time
    // spent starting and reading the measurement cancels from the RX cadence.
    const ClockTicks shortWindow = measureClockTicks(QuartzPeriods / 4, true);
    const ClockTicks longWindow = measureClockTicks(QuartzPeriods, true);
    const Clock first = clockFromTicks(shortWindow);
    const Clock second = clockFromTicks(longWindow);
    Clock corrected{};
    if (shortWindow.quartz && longWindow.quartz > shortWindow.quartz &&
        longWindow.cpu > shortWindow.cpu && longWindow.timer > shortWindow.timer) {
        corrected = clockFromTicks({longWindow.cpu - shortWindow.cpu,
                                    longWindow.timer - shortWindow.timer,
                                    longWindow.quartz - shortWindow.quartz});
    }
    const uint32_t deltaCpu = first.cpuKHz > second.cpuKHz ? first.cpuKHz - second.cpuKHz : second.cpuKHz - first.cpuKHz;
    const uint32_t deltaBus = first.busKHz > second.busKHz ? first.busKHz - second.busKHz : second.busKHz - first.busKHz;
    if (goodClock(first, true) && goodClock(second, true) && goodClock(corrected, true) &&
        deltaCpu <= 1600u && deltaBus <= 800u &&
        rxProfileMatches(BoostPll) && rxUartMatches(divider, corrected) && gatesClosed() &&
        rfLocked() && rfSdm() == state.rxSdm && probeIq(corrected.cpuKHz / 80u)) {
        state.clock = clock = corrected;
        return true;
    }

    // Return READY only at a verified clock, with the RX path still usable.
    if (!restoreRx160(clock)) clock = {};
    return false;
}

LIVE_CLOCK_CODE bool restoreRx160(Clock &clock) {
    if (!state.receiving) {
        clock = state.clock;
        return false;
    }
    const bool switched = state.rxBoosted;
    if (restoreRxClock(clock) && gatesClosed() && rfLocked() &&
        (!switched || (rfSdm() == state.rxSdm && probeIq()))) return true;
    powerOffRx();
    return false;
}

LIVE_CLOCK_CODE bool stopRx(Clock &clock) {
    if (!state.receiving) {
        clock = state.clock;
        return state.booted && !state.boosted && goodClock(clock, false);
    }
    const bool restored = restoreRxClock(clock);
    powerOffRx();
    return restored;
}

LIVE_CLOCK_CODE void stopRx() {
    Clock clock;
    (void)stopRx(clock);
}
} // namespace LivePlatform
