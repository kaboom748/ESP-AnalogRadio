/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP32-C6 direct complex TX. One packed FE_TXDC store per DSP tick.
 * Radio calibration sequence adapted from ESP-AnalogRadio CB_V16/ESP32C6v4
 * and the Arduino-ESP32 3.3.12 C6 libphy.a (SHA-256 fdba95c59c03560620c399f43a72a16230a8ab6fced172f3103ac6a29c36f43a).
 * Register map and word format: cyber-murmel/zsdr
 *   doc/dev/transceiver-registers.md, doc/samples/chain.md, doc/samples/paced.md
 * The C5 TXDC address, DAC scale and enable bit do not carry over to C6.
 */
#include "IqTx.h"
#include "c6_radio.h"
#include "TxLevel.h"
#include "esp_idf_version.h"
#include "esp_rom_sys.h"
#include "soc/soc.h"

#if !CONFIG_IDF_TARGET_ESP32C6 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5)
#error "C6 direct IQ requires ESP32C6 Dev Module with Arduino-ESP32 3.3.12"
#endif

extern "C" {
extern uint8_t phy_param[];
void RFChannelSel(uint16_t channel, int8_t offset);
int rfpll_cap_correct_new(unsigned);
void ram_txcal_debuge_mode(void);
void ram_stop_tx_tone(unsigned);
void txcal_work_mode(void);
void rom_pbus_xpd_tx_off(void);
void set_txclk_en(unsigned);
unsigned rom_chip_i2c_readReg(unsigned, unsigned, unsigned);
void rom_chip_i2c_writeReg(unsigned, unsigned, unsigned, unsigned);
}

namespace {
constexpr uint32_t DacSrc = 0x600a0414u, TxDC = 0x600a0444u;
constexpr uint32_t Tone0 = 0x600a0420u, Tone1 = 0x600a0424u;
constexpr uint32_t Gate = 1u << 18, DcPath = 3u, SampleMask = 0xfffffu;
constexpr uint32_t MinHz = 2401000000u, MaxHz = 2482500000u;
constexpr unsigned Span = 511;
struct Saved {
    uint32_t dc, src, tone0, tone1;
};
Saved saved;
uint32_t lo;
unsigned nativeRf;
bool prepared, debugMode;
DRAM_ATTR bool active;
DRAM_ATTR uint32_t baseWord;
const char *reason = "TX_IDLE";

inline void fence() { asm volatile("fence iorw,iorw" ::: "memory"); }

inline __attribute__((always_inline)) uint32_t code(int value) {
    // APWR and noise-shaped rounding are already applied in the DSP.
    value = value > 511 ? 511 : value < -512 ? -512 : value;
    return uint32_t(value) & 0x3ffu;
}

bool dcSelected() {
    return !((REG_READ(Tone0) | REG_READ(Tone1)) & Gate) &&
           (REG_READ(DacSrc) & DcPath) == DcPath &&
           (REG_READ(TxDC) & SampleMask) == 0u;
}

void selectZero() {
    // C6 ram_stop_tx_tone selects both DC branches, keeping TX clocks up.
    // Preserve reserved bits; C6 has no separate C5-style branch scale.
    baseWord = REG_READ(TxDC) & ~SampleMask;
    REG_WRITE(TxDC, baseWord);
    ram_stop_tx_tone(1u);
    fence();
}
} // namespace

extern "C" unsigned iq_tx_limit(void) { return Span; }
extern "C" uint64_t iq_tx_lo_hz(void) { return lo; }
extern "C" unsigned iq_tx_rf(void) { return nativeRf; }
extern "C" const char *iq_tx_error(void) { return reason; }
extern "C" bool IRAM_ATTR iq_tx_ok(void) { return active; }

extern "C" void IRAM_ATTR iq_tx_write(int i, int q) {
    if (active) REG_WRITE(TxDC, baseWord | code(i) | (code(q) << 10));
}

extern "C" void iq_tx_off(void) {
    active = false;
    if (!debugMode) return;
    REG_WRITE(TxDC, baseWord);
    fence();
    set_txclk_en(0u);
    rom_pbus_xpd_tx_off();
    txcal_work_mode();
    rom_pbus_xpd_tx_off();
    set_txclk_en(0u);
    debugMode = false;
}

extern "C" void iq_tx_release(void) {
    iq_tx_off();
    if (!prepared) return;
    // Never re-enable a pre-existing CW generator on the way back to RX.
    REG_WRITE(Tone0, saved.tone0 & ~Gate);
    REG_WRITE(Tone1, saved.tone1 & ~Gate);
    REG_WRITE(TxDC, saved.dc);
    REG_WRITE(DacSrc, saved.src);
    fence();
    prepared = false;
}

extern "C" bool iq_tx_prepare(uint64_t hz, unsigned apwr) {
    iq_tx_release();
    lo = 0;
    nativeRf = 0;
    if (hz < MinHz || hz > MaxHz || apwr > isb::txApwrMax) {
        reason = "TX_RANGE";
        return false;
    }
    if (c6_radio_init() != ESP_OK) {
        reason = "TX_INIT";
        return false;
    }
    c6_radio_idle();
    saved = { REG_READ(TxDC), REG_READ(DacSrc), REG_READ(Tone0), REG_READ(Tone1) };
    if ((saved.tone0 | saved.tone1) & Gate) {
        reason = "TX_NCO_BUSY";
        return false;
    }
    prepared = true;
    // Match the C6 vendor calibration channel and bounded PLL capacitor
    // correction from the V16 adapter, omitting its tone-start command.
    int channel = (int64_t(hz) - 2407000000LL + 2500000LL) / 5000000LL;
    channel = channel < 1 ? 1 : channel > 13 ? 13 : channel;
    RFChannelSel(uint16_t(channel), 0);
    if (phy_param[10]) {
        for (unsigned n = 0; n < 10; ++n) {
            esp_rom_delay_us(20);
            if (!rfpll_cap_correct_new(phy_param[9])) break;
        }
    }
    // The C6's alternate LO path uses a different divider. Keep the same
    // normal route used for 2.4 GHz reception in c6_radio.c.
    const unsigned route = rom_chip_i2c_readReg(0x62u, 1u, 16u);
    if (route & 8u) rom_chip_i2c_writeReg(0x62u, 1u, 16u, route & ~8u);
    if (c6_radio_set_frequency_only(uint32_t(hz) - 20000u) != ESP_OK) {
        reason = "TX_LO";
        iq_tx_release();
        return false;
    }
    lo = c6_radio_frequency_hz();
    // In 3.3.12 ram_txcal_debuge_mode uses phy_param[18] and BB=0.
    // ram_pbus_xpd_tx_on adds 448 to the RF code in a 9-bit field.
    nativeRf = phy_param[18];
    if (nativeRf > 63u || lo > hz || hz-lo < 19500u || hz-lo > 20500u) {
        reason = nativeRf > 63u ? "TX_PHY_GAIN" : "TX_LO";
        iq_tx_release();
        return false;
    }
    selectZero();
    reason = "OK";
    return true;
}

extern "C" bool iq_tx_key(void) {
    if (!prepared || debugMode) {
        reason = "TX_STATE";
        iq_tx_release();
        return false;
    }
    if (!dcSelected() || phy_param[18]!=nativeRf ||
        (rom_chip_i2c_readReg(0x62u, 1u, 16u) & 8u)) {
        reason = "TX_PRECHECK";
        iq_tx_release();
        return false;
    }
    // Native TX-only startup loads calibrated RF gain and DCO and turns
    // on the DAC clock. No V16 FM NCO word is staged or clocked here.
    ram_txcal_debuge_mode();
    debugMode = true;
    selectZero();
    if (!dcSelected() || phy_param[18]!=nativeRf || (rom_chip_i2c_readReg(0x62u, 1u, 16u) & 8u)) {
        reason = "TX_REGISTER";
        iq_tx_release();
        return false;
    }
    active = true;
    return true;
}
