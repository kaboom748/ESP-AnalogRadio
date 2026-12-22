/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3 only. Arduino-ESP32 3.3.12 / ESP-IDF 5.5.5, ld/libphy.a
 * SHA256 038ac2bc37dc297e295811bc095d2b360a49aa0dddaa51ccb4b60ce2d1b2b73f.
 * PHY ABI and data layout are private. Recheck before changing SDK.
 */
#include "e32_tx_radio.h"
#include "e32_radio.h"
#include "esp_idf_version.h"
#include "soc/soc.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5)
#error "Use ESP32S3 Dev Module with Arduino-ESP32 3.3.12"
#endif

extern "C" {
/* The native pair manages PBUS, TX clock, calibrated PA/BB and DCO.
 * No access to the Classic PHY dispatch table or its calibration offsets. */
void txcal_debuge_mode(void);
void txcal_work_mode(void);
void rom_set_txclk_en(unsigned enabled);
void rom_pbus_xpd_tx_off(void);
extern uint8_t phy_param[];
}

namespace {
/* phy_reg.o/start_tx_tone_step, offsets 0x27..0x119. The vendor
 * implementation performs two RMWs on Fraction. We instead compose
 * both fields before the deadline and use one store on each edge. */
constexpr uint32_t Tone1=0x60006040u, Tone2=0x60006044u;
constexpr uint32_t Fraction=E32_TX_FRACTION_REG;
constexpr uint32_t Gate=1u<<18, FineMode=1u<<29, Fields=0x0fffffffu;
constexpr uint32_t FractionMask=15u, Check=Gate|FineMode|(255u<<10)|1023u;
/* start_tx_tone_step and stop_tx_tone use these common path controls. */
constexpr uint32_t TxControl=0x60006000u, Bypass=1u<<26;
constexpr uint32_t ToneControl=0x600061e4u, ToneEnable=1u<<10;
/* ESP32-S3 ROM rom_set_txclk_en controls both fields together. */
constexpr uint32_t Clocks=0x60006110u, TxClockMask=3u<<16;
static_assert(E32_SYNC_MIN_K==8 && E32_SYNC_MAX_K==11 &&
              E32_SYNC_INITIAL_K==9 && E32_PCM_NCO_CENTER_X2==19,
              "Paired fraction-only mode requires K8..11 and K9.5 centre");
static DRAM_ATTR e32_nco_words_t words[E32_SYNC_MAX_K+1];
static DRAM_ATTR uint32_t muted1,muted2;
static DRAM_ATTR bool owned,keyed;
static bool inDebug;
static uint32_t saved1,saved2,savedFine,loHz;
static uint16_t rfGain,bbGain,ncoAttenuation;

inline __attribute__((always_inline)) void fence(){asm volatile("memw":::"memory");}

bool staged() {
    const e32_nco_words_t &initial=words[E32_SYNC_INITIAL_K];
    return !((REG_READ(Tone1)^initial.primary)&Check) &&
           !((REG_READ(Tone2)^initial.secondary)&Check) &&
           !((REG_READ(Fraction)^initial.fraction)&FractionMask);
}

void close_path() {
    rom_set_txclk_en(0u);
    rom_pbus_xpd_tx_off();
    if(inDebug) {
        txcal_work_mode();
        inDebug=false;
        rom_pbus_xpd_tx_off();
    }
}
}

extern "C" bool e32_tx_radio_prepare(uint32_t carrier_hz,uint8_t apwr) {
    return e32_tx_radio_prepare_shifted(carrier_hz,apwr,E32_PCM_NCO_CENTER_X2);
}

extern "C" bool e32_tx_radio_prepare_shifted(uint32_t carrier_hz,uint8_t apwr,unsigned center_x2) {
    if(carrier_hz<E32_TX_MIN_CARRIER_HZ || carrier_hz>2482500000u ||
       apwr>191u || center_x2!=E32_PCM_NCO_CENTER_X2)return false;
    e32_tx_radio_release();
    if(e32_radio_tune(carrier_hz)!=ESP_OK)return false;
    close_path();
    // Round directly on the S3 kHz interface, without an intermediate
    // Classic PLL quantization. LO = carrier - 9.5 * 39062.5 Hz.
    const uint64_t lo4=4ull*carrier_hz-uint64_t(center_x2)*E32_TX_NCO_STEP_HZ_X2;
    const uint32_t requested=uint32_t((lo4+2000u)/4000u)*1000u;
    if(e32_radio_set_frequency_only(requested)!=ESP_OK)return false;
    loHz=e32_radio_frequency_hz();
    // Read the selected RF and BB stage using the offsets consumed by
    // txcal_debuge_mode. Preserve the PHY's selection and its DCO.
    const unsigned stage=phy_param[0x20c];
    if(stage>=18u)return false;
    rfGain=phy_param[14+stage];
    const unsigned bb=32+2*stage;
    bbGain=uint16_t(phy_param[bb])|(uint16_t(phy_param[bb+1])<<8);
    // Preliminary APWR curve. Keep headroom for two coherent tones,
    // and never wrap the signed eight-bit attenuation into gain.
    // This preserves the control direction, not a calibrated dBm scale.
    ncoAttenuation=e32_tx_radio_attenuation(apwr);
    const uint32_t gain=uint32_t(uint8_t(0u-unsigned(ncoAttenuation)))<<10;
    saved1=REG_READ(Tone1);
    saved2=REG_READ(Tone2);
    savedFine=REG_READ(Fraction);
    muted1=(saved1&~Fields)|FineMode|gain;
    muted2=(saved2&~Fields)|FineMode|gain;
    for(unsigned k=E32_SYNC_MIN_K;k<=E32_SYNC_MAX_K;++k) {
        const uint32_t fine=k&3u, coarse=Gate|(k>>2);
        words[k]={(savedFine&~FractionMask)|fine|(fine<<2),
                  muted1|coarse, muted2|coarse};
    }
    owned=true;
    e32_tx_radio_gate_off();
    return true;
}

// Bench mode checks the physical register path, but never enters TX mode.
// Both tone gates and the common enable must stay low, with TX clock off.
extern "C" bool s3_check_muted_path(void) {
    if(!owned || keyed || inDebug)return false;
    for(unsigned k=8;k<=11;++k) {
        if((REG_READ(Clocks)&TxClockMask) || (REG_READ(ToneControl)&ToneEnable) ||
           !(REG_READ(TxControl)&Bypass) || ((REG_READ(Tone1)|REG_READ(Tone2))&Gate))
            return false;
        REG_WRITE(Fraction,words[k].fraction);
        fence();
        if((REG_READ(Fraction)&FractionMask)!=((k-8)*5u))return false;
    }
    return true;
}

extern "C" bool e32_tx_radio_key(void) {
    if(!owned || keyed || inDebug)return false;
    // The clock and PA are still disabled. Load both coarse words here,
    // and keep both coarse frequencies constant throughout the PDM stream.
    if(REG_READ(Clocks)&TxClockMask) {e32_tx_radio_off();return false;}
    const auto &initial=words[E32_SYNC_INITIAL_K];
    REG_WRITE(Fraction,initial.fraction);
    REG_WRITE(Tone1,initial.primary);
    REG_WRITE(Tone2,initial.secondary);
    fence();
    if(!staged() || (REG_READ(Clocks)&TxClockMask)) {e32_tx_radio_off();return false;}
    // The native S3 function keys the clock and applies the calibrated
    // PA/BB pair. Keep the common tone path bypassed until readback.
    inDebug=true;
    txcal_debuge_mode();
    if(!staged() || (REG_READ(Clocks)&TxClockMask)!=TxClockMask) {
        e32_tx_radio_off();return false;
    }
    REG_CLR_BIT(TxControl,Bypass);
    REG_SET_BIT(ToneControl,ToneEnable);
    fence();
    if((REG_READ(TxControl)&Bypass) || !(REG_READ(ToneControl)&ToneEnable)) {
        e32_tx_radio_off();return false;
    }
    // Readback validates control fields. Phase alignment still needs
    // an external RF measurement on the actual board.
    keyed=true;
    return true;
}

extern "C" const e32_nco_words_t *IRAM_ATTR e32_tx_radio_words(void) {return words;}

extern "C" void IRAM_ATTR e32_tx_radio_write_k(unsigned k) {
    if(!keyed || k<E32_SYNC_MIN_K || k>E32_SYNC_MAX_K)return;
    REG_WRITE(Fraction,words[k].fraction);
    fence();
}

extern "C" void IRAM_ATTR e32_tx_radio_gate_off(void) {
    if(!owned)return;
    // Common mute first, before either individual gate. No PHY calls
    // while both cores are in the protected streaming section.
    REG_SET_BIT(TxControl,Bypass);
    REG_CLR_BIT(ToneControl,ToneEnable);
    REG_WRITE(Tone1,muted1);
    REG_WRITE(Tone2,muted2);
    fence();
    keyed=false;
}

extern "C" void e32_tx_radio_off(void) {
    if(!owned)return;
    e32_tx_radio_gate_off();
    close_path();
}

extern "C" void e32_tx_radio_release(void) {
    if(!owned)return;
    e32_tx_radio_off();
    REG_WRITE(Tone1,saved1&~Gate);
    REG_WRITE(Tone2,saved2&~Gate);
    REG_WRITE(Fraction,savedFine);
    fence();
    owned=false;
}
extern "C" uint32_t e32_tx_radio_lo_hz(void){return loHz;}
extern "C" void e32_tx_radio_power(uint16_t *rf,uint16_t *bb,uint16_t *attenuation) {
    if(rf)*rf=rfGain;
    if(bb)*bb=bbGain;
    if(attenuation)*attenuation=ncoAttenuation;
}

// AM-specific additions to the FM S3 radio module.
static_assert(Tone1+16u==Fraction && Tone2==Tone1+4u);
extern "C" uint16_t e32_tx_radio_attenuation(uint8_t apwr) {
    return uint16_t(28u+(unsigned(apwr)*99u+95u)/191u);
}

extern "C" void e32_tx_radio_prime_am(void) {
    if(!owned || keyed)return;
    // Keep calibration intact. Use maximum digital attenuation while
    // the paired gates open and the first blocks are prepared.
    constexpr uint32_t mask=255u<<10, quiet=uint32_t(uint8_t(-127))<<10;
    auto &initial=words[E32_SYNC_INITIAL_K];
    initial.primary=(initial.primary&~mask)|quiet;
    initial.secondary=(initial.secondary&~mask)|quiet;
}

extern "C" bool IRAM_ATTR e32_tx_radio_check_am(const e32_nco_words_t *last) {
    return keyed && !((REG_READ(Tone1)^last->primary)&Check) &&
        !((REG_READ(Tone2)^last->secondary)&Check) &&
        !((REG_READ(Fraction)^last->fraction)&FractionMask) &&
        (REG_READ(Clocks)&TxClockMask)==TxClockMask &&
        !(REG_READ(TxControl)&Bypass) && (REG_READ(ToneControl)&ToneEnable);
}

extern "C" bool e32_tx_radio_release_checked(void) {
    if(!owned)return false;
    e32_tx_radio_release();
    return !keyed && !inDebug && !(REG_READ(Clocks)&TxClockMask) &&
        !(REG_READ(ToneControl)&ToneEnable) &&
        REG_READ(Tone1)==(saved1&~Gate) && REG_READ(Tone2)==(saved2&~Gate) &&
        REG_READ(Fraction)==savedFine;
}
