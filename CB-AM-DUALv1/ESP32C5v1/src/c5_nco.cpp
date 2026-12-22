/* SPDX-License-Identifier: GPL-3.0-or-later
 * Two C5 NCOs. Register fields, K9.5 LO rounding and APWR plans from
 * ESP-AnalogRadio CB_V16 ESP32C5v4/src/c5_tx_radio.cpp. The calibration
 * channel is selected silently. Only a primed PCMT burst can open the PA.
 */
#include "c5_nco.h"
#include "c5_radio.h"
#include "c5_tx_5g_plan.h"
#include "esp_idf_version.h"
#include "soc/soc.h"
#if !CONFIG_IDF_TARGET_ESP32C5 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5)
#error "Use ESP32-C5 with Arduino-ESP32 3.3.12 / IDF 5.5.5"
#endif

extern "C" {
extern uint8_t phy_param[];
void RFChannelSel(uint16_t,int8_t);
void phy_param_track_tot(unsigned,unsigned);
void phy_set_chanfreq(unsigned,unsigned);
void phy_set_rf_freq_offset(unsigned,unsigned,int);
void phy_wifi_get_tx_tab_new(unsigned,int8_t*,uint16_t*,uint16_t*,unsigned);
unsigned phy_txbbgain_to_index(unsigned);
void phy_pbus_debugmode(void);
void phy_pbus_xpd_tx_on(unsigned,unsigned);
void phy_pbus_set_dco(const uint16_t*);
unsigned phy_pbus_rd(unsigned,unsigned);
void phy_i2c_writeReg_Mask(unsigned,unsigned,unsigned,unsigned,unsigned,unsigned);
void phy_txcal_work_mode(void);
void phy_stop_tx_tone(unsigned);
void phy_pbus_xpd_tx_off(void);
void phy_set_txclk_en(unsigned);
}

namespace c5nco {
Stage last{};
DRAM_ATTR Cells cells;
const char *reason="TX_IDLE";
namespace {
constexpr uint32_t Tone1=0x600a041cu,Tone2=0x600a0420u,Fraction=0x600a0428u;
constexpr uint32_t Mux=0x600a040cu,ConstantI=0x600a0410u,ConstantQ=0x600a0414u;
constexpr uint32_t DacScale=0x600a0c04u,Txdc=0x600a0c08u;
constexpr uint32_t Gate=1u<<18,FineMode=1u<<29,Fields=0x0003ffffu;
constexpr uint32_t ScaleMask=0x00ffff00u,DcEnable=1u<<26;
constexpr unsigned CenterX2=19,FirstAtt=127;
constexpr uint32_t IdleGain=((0u-FirstAtt)&255u)<<10;
constexpr uint16_t NativeRf[]={63,63,55,47,39,31,31,23,15,13,7,5,3,2,1,1,1,1};
constexpr uint16_t NativeBb[]={3,3,3,3,3,3,1,1,1,1,1,1,1,1,1,0,0,0};
constexpr int16_t NativePower[]={30,30,27,23,18,12,0,-9,-21,-29,-44,-53,-67,-77,-91,-103,-103,-103};
constexpr int ToneMargin=32;

struct Backup { uint32_t tone1,tone2,fraction,mux,i,q,scale,dc; };
Backup saved;
bool owned,debug;
alignas(4) uint16_t offsets[4];
static inline __attribute__((always_inline)) void fence(){asm volatile("fence iorw,iorw":::"memory");}
static unsigned configuredRf(){return phy_param[42]?473u:39u;}
static bool loadOffsets(bool band5) {
    if(last.dc_index>2u)return false;
    // Use the calibration block for the active C5 frontend.
    const uint8_t *row=phy_param+(band5?0xb6u:0x98u)+4u*last.dc_index;
    offsets[0]=uint16_t(row[0])|(uint16_t(row[1])<<8);
    offsets[1]=uint16_t(row[2])|(uint16_t(row[3])<<8);
    offsets[2]=offsets[3]=256u;
    unsigned used=offsets[0]|offsets[1];
    return used!=0 && used<=511u;
}
static bool readback() {
    const bool band5=last.band==5;
    last.rf_word=phy_pbus_rd(band5?10:6,1)&511u;
    last.bb_word=phy_pbus_rd(1,1)&511u;
    if(last.rf_word!=(band5?last.rf:448u+last.rf) ||
       last.bb_word!=((band5?0u:384u)|(last.bb<<2)))return false;
    for(unsigned n=0;n<4;++n){
        if((phy_pbus_rd(2+(n&1u),1+(n>>1))&511u)!=offsets[n])return false;
    }
    return true;
}
static bool powerPlan(unsigned apwr,bool band5){
    int8_t digital[32]={};uint16_t bb[32]={},rf[32]={};
    phy_wifi_get_tx_tab_new(last.mhz,digital,bb,rf,0u);
    if(band5){
        c5_tx_5g_plan_t p{};
        if(!c5_tx_5g_make_plan(apwr,digital,bb,rf,&p))return false;
        last.rf=p.rf_gain;last.bb=p.bb_gain;last.ask=p.attenuation;
    }else{
        int offset=0;bool found=false;
        for(unsigned n=0;n<18u;++n) {
            if(NativeRf[n]==(rf[0]&63u) && NativeBb[n]==bb[0]) {
                offset=int(digital[0])+NativePower[n];found=true;break;
            }
        }
        if(!found)return false;
        const int baseline=offset-NativePower[0]+ToneMargin;
        unsigned stage=0;
        for(unsigned n=0;n<18u;++n)
            if(baseline+int(apwr)+NativePower[n]-offset>=ToneMargin)stage=n;
        const int attenuation=baseline+int(apwr)+NativePower[stage]-offset;
        if(attenuation<0 || attenuation>127)return false;
        last.rf=NativeRf[stage];last.bb=NativeBb[stage];
        last.ask=unsigned(attenuation);
    }
    if(!last.rf || last.rf>(band5?511u:63u) ||
       (last.bb!=0 && last.bb!=1 && last.bb!=3))return false;
    last.dc_index=phy_txbbgain_to_index(last.bb);
    return loadOffsets(band5);
}
static bool retained(){
    return REG_READ(Tone1)==(cells.first|IdleGain) &&
           REG_READ(Tone2)==(cells.second|IdleGain) &&
           REG_READ(Fraction)==cells.fractions[1] &&
           !(REG_READ(Txdc)&DcEnable) && !(REG_READ(DacScale)&ScaleMask);
}
static bool fail(const char* message){
    reason=message;release();return false;
}
}
void IRAM_ATTR off(){
    if(!owned)return;
    REG_WRITE(Mux,REG_READ(Mux)|3u);fence();
    phy_set_txclk_en(0);phy_pbus_xpd_tx_off();
    REG_WRITE(Tone1,REG_READ(Tone1)&~Gate);
    REG_WRITE(Tone2,REG_READ(Tone2)&~Gate);
    fence();
}
bool release(){
    if(!owned)return last.released;
    off();
    if(debug){
        phy_txcal_work_mode();
        phy_pbus_xpd_tx_off();phy_set_txclk_en(0);
        debug=false;
    }
    REG_WRITE(Tone1,saved.tone1&~Gate);REG_WRITE(Tone2,saved.tone2&~Gate);
    REG_WRITE(Fraction,saved.fraction);REG_WRITE(DacScale,saved.scale);
    REG_WRITE(Txdc,saved.dc&~DcEnable);
    REG_WRITE(ConstantI,saved.i);REG_WRITE(ConstantQ,saved.q);
    REG_WRITE(Mux,saved.mux);fence();
    owned=false;
    last.released=!((REG_READ(Tone1)|REG_READ(Tone2))&Gate) &&
         !(REG_READ(Txdc)&DcEnable) && REG_READ(Fraction)==saved.fraction &&
         REG_READ(Mux)==saved.mux && REG_READ(DacScale)==saved.scale;
    if(!last.released)reason="TX_RESTORE";
    return last.released;
}
bool prepare(uint64_t centerHz,unsigned apwr){
    if(owned && !release())return false;
    last={};last.apwr=apwr;
    if(!c5_tx_frequency_valid(centerHz)||apwr>191u)return fail("TX_RANGE");
    c5_radio_idle();
    if(c5_radio_tune(centerHz)!=ESP_OK)return fail("TX_TUNE");
    const bool band5=c5_frequency_is_5g(centerHz);
    last.band=band5?5u:24u;last.mhz=unsigned((centerHz+500000ull)/1000000ull);
    saved={REG_READ(Tone1),REG_READ(Tone2),REG_READ(Fraction),REG_READ(Mux),
           REG_READ(ConstantI),REG_READ(ConstantQ),REG_READ(DacScale),REG_READ(Txdc)};
    if((saved.tone1|saved.tone2)&Gate)return fail("TX_NCO_BUSY");
    owned=true;
    RFChannelSel(uint16_t(last.mhz),0);
    phy_param_track_tot(0,0);
    if(band5)phy_set_chanfreq(last.mhz,0);
    last.native_rf=configuredRf();
    if((last.native_rf==473u)!=band5)return fail("TX_PHY_BAND");
    if(!powerPlan(apwr,band5))return fail("TX_TABLE");
    // At 127 the ASK register cannot follow any reduction in envelope.
    // Keep the V16 power law exactly and decline this unmodulatable setting.
    if(last.ask>=127u)return fail("TX_ASK_RANGE");
    last.calibrated=true;
    // V48 K9.5 center. Keep uint64_t all the way to the MHz/kHz split.
    const uint64_t khz=(centerHz*4ull-78125ull*CenterX2+2000ull)/4000ull;
    last.lo=khz*1000ull;
    phy_set_rf_freq_offset(phy_param[49],unsigned(khz/1000u),int(khz%1000u));
    phy_stop_tx_tone(1);phy_pbus_xpd_tx_off();phy_set_txclk_en(0);
    phy_pbus_debugmode();debug=true;
    REG_WRITE(Mux,REG_READ(Mux)|3u);
    REG_WRITE(Txdc,REG_READ(Txdc)&~DcEnable);
    REG_WRITE(DacScale,REG_READ(DacScale)&~ScaleMask);
    const uint32_t fraction=REG_READ(Fraction)&~15u;
    for(unsigned j=0;j<4;++j)cells.fractions[j]=fraction|j|(j<<2);
    cells.first=(REG_READ(Tone1)&~(Fields|Gate))|FineMode|Gate|2u;
    cells.second=(REG_READ(Tone2)&~(Fields|Gate))|FineMode|Gate|2u;
    REG_WRITE(Fraction,cells.fractions[1]);
    REG_WRITE(Tone1,cells.first|IdleGain);REG_WRITE(Tone2,cells.second|IdleGain);
    fence();
    if(!retained())return fail("TX_SYNC_PRELOAD");
    reason="OK";return true;
}
bool key(){
    if(!owned||!debug||last.keyed||!retained()||configuredRf()!=last.native_rf)return fail("TX_SYNC_KEY");
    phy_pbus_xpd_tx_on(last.rf,last.bb);
    phy_pbus_set_dco(offsets);
    if(last.band==24u)phy_i2c_writeReg_Mask(110,1,13,2,2,1);
    if(!readback())return fail("TX_READBACK");
    REG_WRITE(ConstantI,0);REG_WRITE(ConstantQ,0);
    phy_set_txclk_en(1);
    REG_WRITE(Mux,REG_READ(Mux)&~3u);fence();
    if(!retained()||(REG_READ(Mux)&3u))return fail("TX_REGISTER");
    last.checked=true;last.keyed=true;
    return true;
}
} // namespace c5nco

