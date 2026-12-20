/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-C5 direct IQ on Arduino-ESP32 3.3.12 / IDF 5.5.5.
 * Bring-up derived from kaboom748/ESP-AnalogRadio V16 ESP32C5v4 and
 * local libphy.a. TX DC field/scale guidance: cyber-murmel/zsdr,
 * doc/dev/transmit-registers.md, doc/samples/paced.md, doc/radio/gain.md.
 * No autonomous transmit engine and no tone synthesis in the sample path.
 */
#include "c5_iq_tx.h"
#include "c5_radio.h"
#include "esp_idf_version.h"
#include "soc/soc.h"
#include "TxLevel.h"

#if !CONFIG_IDF_TARGET_ESP32C5 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5)
#error "C5 direct IQ pins the private PHY ABI to Arduino ESP32 3.3.12 / IDF 5.5.5"
#endif

extern "C" {
void RFChannelSel(uint16_t, int8_t);
void phy_param_track_tot(unsigned, unsigned);
void phy_txcal_debuge_mode_new(void);
void phy_txcal_work_mode(void);
void phy_stop_tx_tone(unsigned);
void phy_pbus_xpd_tx_off(void);
void phy_set_txclk_en(unsigned);
}

namespace {
constexpr uint32_t TXDC=0x600a0c08u, SCALE=0x600a0c04u;
constexpr uint32_t MUX=0x600a040cu,T1=0x600a041cu,T2=0x600a0420u;
constexpr uint32_t IQ_MASK=(1u<<20)-1, ENABLE=1u<<26, GATE=1u<<18;
constexpr uint32_t BRANCH=0x00ffff00u;
struct Backup {uint32_t dc,scale,mux,t1,t2;};
static Backup saved;
static uint64_t lo;
static DRAM_ATTR uint32_t baseWord;
static DRAM_ATTR bool active;
static bool prepared,inDebug;
static const char *err="TX_IDLE";
static inline void fence(){asm volatile("fence iorw,iorw":::"memory");}

static inline __attribute__((always_inline)) uint32_t code(int v) {
    // The DSP applies APWR before its 10-bit error feedback quantizer.
    // A second rounding here would lose small IQ steps at weak settings.
    v=v>511?511:v< -512?-512:v;
    return uint32_t(v)&1023u;
}
}
extern "C" void IRAM_ATTR c5_iq_tx_write(int i,int q) {
    if(!active)return;
    // One APB store. Do not read-modify-write the live sample or touch NCOs.
    REG_WRITE(TXDC,baseWord|code(i)|(code(q)<<10));
}
extern "C" void c5_iq_tx_off(void) {
    active=false;
    if(!inDebug)return;
    REG_WRITE(TXDC,baseWord);fence();
    phy_set_txclk_en(0);
    phy_pbus_xpd_tx_off();
    phy_txcal_work_mode();
    phy_pbus_xpd_tx_off();
    inDebug=false;
}
extern "C" void c5_iq_tx_release(void) {
    c5_iq_tx_off();
    if(!prepared)return;
    REG_WRITE(T1,saved.t1&~GATE);
    REG_WRITE(T2,saved.t2&~GATE);
    REG_WRITE(SCALE,saved.scale);
    REG_WRITE(TXDC,saved.dc);
    REG_WRITE(MUX,saved.mux);
    fence();
    prepared=false;
}
extern "C" bool c5_iq_tx_prepare(uint64_t hz,unsigned apwr) {
    c5_iq_tx_release();
    lo=0;
    if(!c5_tx_frequency_valid(hz) || apwr>isb::txApwrMax){
        err="TX_RANGE";return false;
    }
    c5_radio_idle();
    if(c5_radio_tune(hz)!=ESP_OK){err="TX_TUNE";return false;}
    saved={REG_READ(TXDC),REG_READ(SCALE),REG_READ(MUX),REG_READ(T1),REG_READ(T2)};
    prepared=true;
    // V16 uses the rounded MHz as the calibration channel on the selected band.
    // Select the channel before final LO adjustment. No test tone is started.
    RFChannelSel(uint16_t((hz+500000u)/1000000u),0);
    phy_param_track_tot(0,0);
    if(c5_radio_set_frequency_only(hz-20000u)!=ESP_OK){
        err="TX_LO";c5_iq_tx_release();return false;
    }
    lo=c5_radio_frequency_hz();
    err="OK";return true;
}
extern "C" bool c5_iq_tx_key(void) {
    if(!prepared || inDebug){err="TX_STATE";return false;}
    // Stock CW startup's calibrated PA/BB, DCO and clock, omitting its NCO.
    // Tone stop disables both generators, selects the DC path and resets
    // the two DAC gain bytes to 0xff, so program gain AFTER this call.
    phy_stop_tx_tone(1);
    baseWord=(REG_READ(TXDC)&~IQ_MASK)|ENABLE;
    REG_WRITE(TXDC,baseWord);
    phy_txcal_debuge_mode_new();
    inDebug=true;
    phy_stop_tx_tone(1);
    // Scale 1 per branch on this short link.
    // This is a conservative starting point, not a calibrated power limit.
    REG_WRITE(SCALE,(REG_READ(SCALE)&~BRANCH)|0x00010100u);
    baseWord=(REG_READ(TXDC)&~IQ_MASK)|ENABLE;
    REG_WRITE(TXDC,baseWord);fence();
    if(((REG_READ(T1)|REG_READ(T2))&GATE) ||
       (REG_READ(TXDC)&(IQ_MASK|ENABLE))!=ENABLE ||
       (REG_READ(SCALE)&BRANCH)!=0x00010100u) {
        err="TX_REGISTER";c5_iq_tx_release();return false;
    }
    active=true;return true;
}
extern "C" uint64_t c5_iq_tx_lo_hz(void){return lo;}
extern "C" const char *c5_iq_tx_error(void){return err;}
