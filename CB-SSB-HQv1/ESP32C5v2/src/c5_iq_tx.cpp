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
extern uint8_t phy_param[];
void RFChannelSel(uint16_t, int8_t);
void phy_param_track_tot(unsigned, unsigned);
void phy_txcal_debuge_mode_new(void);
void phy_wifi_get_tx_tab_new(unsigned, int8_t *, uint16_t *, uint16_t *, unsigned);
unsigned phy_txbbgain_to_index(unsigned);
void phy_pbus_debugmode(void);
void phy_pbus_xpd_tx_on(unsigned, unsigned);
void phy_pbus_set_dco(const uint16_t *);
unsigned phy_pbus_rd(unsigned, unsigned);
void phy_en_pwdet(void);
void phy_pwdet_sar2_init(void);
void phy_i2c_writeReg_Mask(unsigned,unsigned,unsigned,unsigned,unsigned,unsigned);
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
static unsigned nativeRf;
static C5TxStage stage;
static bool useCalibrated=true;
alignas(4) static uint16_t offsets[4];
static DRAM_ATTR uint32_t baseWord;
static DRAM_ATTR bool active;
static bool prepared,inDebug;
static const char *err="TX_IDLE";
static inline void fence(){asm volatile("fence iorw,iorw":::"memory");}
// Arduino-ESP32 3.3.12 phy_txcal_debuge_mode_new(): band selects the
// native RF argument, BB is 1 in both cases. Profile 0 preserves that path.
static unsigned configuredRf(){return phy_param[42]?473u:39u;}
static bool loadOffsets(bool band5) {
    if(stage.dc_index>2u)return false;
    // These are different PHY calibration blocks on the C5. Only the
    // first two words are variable, unlike the four-word C6 calibration.
    const uint8_t *row=phy_param+(band5?0xb6u:0x98u)+4u*stage.dc_index;
    offsets[0]=uint16_t(row[0])|(uint16_t(row[1])<<8);
    offsets[1]=uint16_t(row[2])|(uint16_t(row[3])<<8);
    offsets[2]=offsets[3]=256u;
    unsigned used=offsets[0]|offsets[1];
    return used!=0 && used<=511u;
}
static bool readback() {
    const bool band5=stage.native_rf==473u;
    stage.rf_word=phy_pbus_rd(band5?10:6,1)&511u;
    stage.bb_word=phy_pbus_rd(1,1)&511u;
    if(stage.rf_word!=(band5?stage.rf:448u+stage.rf) ||
       stage.bb_word!=((band5?0u:384u)|(stage.bb<<2)))return false;
    for(unsigned n=0;n<4;++n){
        if((phy_pbus_rd(2+(n&1u),1+(n>>1))&511u)!=offsets[n])return false;
    }
    return true;
}
static bool selectZero(){
    phy_stop_tx_tone(1);
    // The stop primitive resets both scales, so restore V1's scale AFTER it.
    REG_WRITE(SCALE,(REG_READ(SCALE)&~BRANCH)|0x00010100u);
    baseWord=(REG_READ(TXDC)&~IQ_MASK)|ENABLE;
    REG_WRITE(TXDC,baseWord);fence();
    return !((REG_READ(T1)|REG_READ(T2))&GATE) &&
           (REG_READ(TXDC)&(IQ_MASK|ENABLE))==ENABLE &&
           (REG_READ(SCALE)&BRANCH)==0x00010100u;
}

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
extern "C" const C5TxStage *c5_iq_tx_last_stage(void){return &stage;}
extern "C" bool c5_iq_tx_profile(void){return useCalibrated;}
extern "C" bool c5_iq_tx_set_profile(bool enabled){
    if(prepared || active || inDebug)return false;
    useCalibrated=enabled;
    return true;
}
extern "C" bool c5_iq_tx_preview(uint64_t hz,C5TxStage *out){
    if(!out || active || inDebug || !c5_tx_frequency_valid(hz))return false;
    const bool band5=c5_frequency_is_5g(hz);
    if((phy_param[42]!=0)!=band5)return false;
    const unsigned mhz=unsigned((hz+500000ull)/1000000ull);
    int8_t digital[32]={};
    uint16_t bb[32]={},rf[32]={};
    // The C5 takes the dial frequency in MHz, not the C6 Wi-Fi channel.
    // Take the first calibrated analog pair. The DSP already applies APWR.
    phy_wifi_get_tx_tab_new(mhz,digital,bb,rf,0);
    *out={mhz,configuredRf(),rf[0],bb[0],0,0,0,digital[0],false,false};
    if(!rf[0] || rf[0]>(band5?511u:63u) ||
       (bb[0]!=0 && bb[0]!=1 && bb[0]!=3))return false;
    out->dc_index=phy_txbbgain_to_index(bb[0]);
    if(out->dc_index>2u)return false;
    out->calibrated=true;
    return true;
}
extern "C" void c5_iq_tx_off(void) {
    active=false;
    if(!inDebug)return;
    REG_WRITE(TXDC,baseWord);fence();
    phy_set_txclk_en(0);
    phy_pbus_xpd_tx_off();
    phy_txcal_work_mode();
    phy_pbus_xpd_tx_off();
    phy_set_txclk_en(0);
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
    lo=0;nativeRf=0;stage={};
    if(!c5_tx_frequency_valid(hz) || apwr>isb::txApwrMax){
        err="TX_RANGE";return false;
    }
    c5_radio_idle();
    if(c5_radio_tune(hz)!=ESP_OK){err="TX_TUNE";return false;}
    saved={REG_READ(TXDC),REG_READ(SCALE),REG_READ(MUX),REG_READ(T1),REG_READ(T2)};
    if((saved.t1|saved.t2)&GATE){err="TX_NCO_BUSY";return false;}
    prepared=true;
    // V16 uses the rounded MHz as the calibration channel on the selected band.
    // Select the channel before final LO adjustment. No test tone is started.
    RFChannelSel(uint16_t((hz+500000u)/1000000u),0);
    phy_param_track_tot(0,0);
    if(c5_radio_set_frequency_only(hz-20000u)!=ESP_OK){
        err="TX_LO";c5_iq_tx_release();return false;
    }
    lo=c5_radio_frequency_hz();
    if(lo>hz||hz-lo<19500u||hz-lo>20500u){
        err="TX_LO";c5_iq_tx_release();return false;
    }
    nativeRf=configuredRf();
    if((nativeRf==473u)!=c5_frequency_is_5g(hz)){
        err="TX_PHY_BAND";c5_iq_tx_release();return false;
    }
    if(useCalibrated){
        if(!c5_iq_tx_preview(hz,&stage)){
            err="TX_TABLE";c5_iq_tx_release();return false;
        }
    }else{
        stage={unsigned((hz+500000ull)/1000000ull),nativeRf,nativeRf,1,
               phy_txbbgain_to_index(1),0,0,0,false,false};
    }
    if(!loadOffsets(c5_frequency_is_5g(hz))){
        err="TX_DC_CAL";c5_iq_tx_release();return false;
    }
    err="OK";return true;
}
extern "C" bool c5_iq_tx_key(void) {
    if(!prepared || inDebug){err="TX_STATE";return false;}
    // Check the DC path before enabling the PA and again after PHY setup.
    if(configuredRf()!=nativeRf || !selectZero()){
        err="TX_PRECHECK";c5_iq_tx_release();return false;
    }
    if(stage.calibrated){
        // Same order as the C5 3.3.12 debug setup, with the selected
        // PA/BB pair and its band-specific DC correction. No CW generator.
        phy_pbus_debugmode();
        phy_pbus_xpd_tx_on(stage.rf,stage.bb);
        phy_pbus_set_dco(offsets);
        phy_set_txclk_en(1);
        phy_en_pwdet();
        phy_pwdet_sar2_init();
        phy_i2c_writeReg_Mask(110,1,13,2,2,1);
    }else phy_txcal_debuge_mode_new();
    inDebug=true;
    if(!selectZero()||configuredRf()!=nativeRf) {
        err="TX_REGISTER";c5_iq_tx_release();return false;
    }
    if(!readback()){
        err="TX_READBACK";c5_iq_tx_release();return false;
    }
    stage.checked=true;
    active=true;return true;
}
extern "C" uint64_t c5_iq_tx_lo_hz(void){return lo;}
extern "C" unsigned c5_iq_tx_rf(void){return stage.rf;}
extern "C" const char *c5_iq_tx_error(void){return err;}
