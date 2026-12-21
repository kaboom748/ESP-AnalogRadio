/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3, Arduino-ESP32 3.3.12, private PHY ABI. Derived from
 * ESP32v1/IqTx.cpp, S3 FM e32_tx_radio.cpp and S3 ld/libphy.a
 * SHA256 038ac2bc37dc297e295811bc095d2b360a49aa0dddaa51ccb4b60ce2d1b2b73f.
 *
 * S3 rom_pbus_force_test and rom_pbus_set_dco use a 9-bit code at
 * destinations 2 and 3 in banks 1 and 2. The axes are sequential.
 * A muted probe checks digital readback only. RF polarity, linearity
 * and the phase error from the two strobes require bench measurements.
 */
#include "IqTx.h"
#include "e32_radio.h"
#include "TxLevel.h"
#include "esp_idf_version.h"
#include "soc/soc.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5) || F_CPU != 240000000L
#error "Use ESP32S3 Dev Module, Arduino-ESP32 3.3.12 and 240 MHz"
#endif

extern "C" {
extern uint8_t phy_param[];
void rom_pbus_debugmode(void);
void rom_pbus_workmode(void);
void rom_set_txclk_en(unsigned enabled);
unsigned rom_pbus_rd(unsigned dest,unsigned bank);
unsigned rom_txbbgain_to_index(unsigned gain);
}

namespace {
constexpr uint32_t PC=0x60006104u, Control=0x6000610cu, PS=0x60006110u;
constexpr uint32_t Busy=1u<<31, TxClock=3u<<16, Strobe=2u, Force=1u;
constexpr uint32_t Retain=0xfffe0001u, AutoMode=1u<<27;
constexpr uint32_t T1=0x60006040u,T2=0x60006044u,T3=0x6000604cu,Gate=1u<<18;
constexpr uint32_t TxControl=0x60006000u,Bypass=1u<<26;
constexpr uint32_t ToneControl=0x600061e4u,ToneEnable=1u<<10;
static uint32_t savedPC,savedControl,lo;
static uint16_t rfGain,bbGain;
static unsigned coarse8;
static bool hybrid=true;
static unsigned selected=1;
static bool prepared,debug;
static const char *failure="TX_IDLE";

// S3 3.3.12 phy_tx_gain.o/tx_gain_set installs one of two 18-entry
// tables in phy_param. Offsets 14, 32 and 68 hold RF, BB and signed
// gain relative to the native row. The same levels are subtracted from
// quarter-dB PHY targets by ram_wifi_get_tx_gain/get_tx_gain_value.
// These are nominal gain differences, not calibrated RF output in dBm.
constexpr unsigned stages=18;
static uint16_t phyWord(unsigned offset){
    return uint16_t(phy_param[offset])|(uint16_t(phy_param[offset+1])<<8);
}
static int level4(unsigned row){
    return int16_t(phyWord(68u+row*2u));
}
static void planRf(unsigned native,unsigned apwr){
    // Preserve the selected DCO row and BB. If the SDK layout or order
    // differs, keep native RF and let the DSP perform all attenuation.
    rfGain=phy_param[14u+native];
    coarse8=0;
    if(!hybrid || !apwr || level4(native)!=0)return;
    unsigned candidate=native,loss8=0;
    int previous=256;
    for(unsigned n=0;n<stages;++n){
        const unsigned rf=phy_param[14u+n];
        const unsigned bb=phyWord(32u+n*2u);
        const int level=level4(n);
        if(rf>127u || bb>511u || level>=previous || level< -255)return;
        previous=level;
        if(n<=native || bb!=bbGain || !rf)continue;
        // RF *codes* need not be monotonic. Only the PHY gain table
        // order matters. Never select a stronger level or overshoot APWR.
        const unsigned loss=2u*unsigned(-level);
        if(loss<=apwr){
            if(rf==rfGain)return;
            candidate=n;
            loss8=loss;
        }
    }
    rfGain=phy_param[14u+candidate];
    coarse8=loss8;
}
struct Hot {
    uint32_t base,x0,y0;
    uint16_t dco[4];
    int limit;
    bool live,timeout;
};
static DRAM_ATTR Hot h;
#define TX_INLINE inline __attribute__((always_inline))
TX_INLINE unsigned tick(){unsigned c;asm volatile("rsr.ccount %0":"=a"(c));return c;}
TX_INLINE void store(uint32_t addr,uint32_t value){
    REG_WRITE(addr,value);
    asm volatile("memw":::"memory");
}
TX_INLINE uint32_t command(unsigned dest,unsigned bank,unsigned value){
    return h.base|(bank<<15)|(dest<<2)|(value<<6);
}
// Bounded version of rom_pbus_force_test. All sample-path state in DRAM.
// At 240 MHz each 144 kpair/s slot is 1666 or 1667 cycles long.
TX_INLINE bool post(uint32_t word){
    store(PC,word|Strobe);
    const unsigned start=tick();
    while(REG_READ(PS)&Busy){
        if(tick()-start>=480u){
            store(PS,REG_READ(PS)&~(Busy|TxClock));
            store(PC,word&~Force);
            h.timeout=true;
            h.live=false;
            return false;
        }
    }
    store(PC,word);
    return true;
}
TX_INLINE bool pair(int i,int q){
    const int span=h.limit;
    i=i>span?span:i< -span?-span:i;
    q=q>span?span:q< -span?-span:q;
    const uint32_t x=h.x0+uint32_t(i*64);
    const uint32_t y=h.y0-uint32_t(q*64);
    return post(x)&&post(y);
}
static bool tonesOff(){
    return !((REG_READ(T1)|REG_READ(T2)|REG_READ(T3))&Gate) &&
           !(REG_READ(ToneControl)&ToneEnable) && (REG_READ(TxControl)&Bypass);
}
static bool muted(){
    return !(REG_READ(PS)&(Busy|TxClock)) && tonesOff();
}
static bool forced(){
    return (REG_READ(PC)&(Force|Strobe))==Force;
}
static bool readPair(unsigned bank,unsigned x,unsigned y){
    return (rom_pbus_rd(2,bank)&511u)==x && (rom_pbus_rd(3,bank)&511u)==y;
}
static bool centers(){
    for(unsigned k=0;k<4;++k)
        if(!post(command(2u+(k&1u),1u+(k>>1),h.dco[k])))return false;
    return readPair(1,h.dco[0],h.dco[1]) && readPair(2,h.dco[2],h.dco[3]);
}
// Same shutdown destinations as S3 rom_pbus_xpd_tx_off. Never enter the
// ROM's open-ended busy loop after a failed write.
static bool powerDown(){
    return post(command(4,1,0)) && post(command(5,1,0)) &&
           post(command(1,1,0)) && post(command(1,2,0)) && post(command(0,1,0));
}
static void restoreBus(){
    if(!(REG_READ(PS)&Busy))rom_pbus_workmode();
    store(PC,savedPC&~(Force|Strobe));
    store(Control,(REG_READ(Control)&~AutoMode)|(savedControl&AutoMode));
    debug=false;
}
static bool fail(const char *msg){
    failure=msg;
    iq_tx_release();
    return false;
}
static bool acquire(){
    if(!muted() || (REG_READ(PC)&(Force|Strobe)))return false;
    rom_pbus_debugmode();
    debug=true;
    h.base=REG_READ(PC)&Retain;
    if(!forced() || !muted())return false;
    const unsigned idx=2*(selected-1);
    h.x0=command(2,selected,h.dco[idx]);
    h.y0=command(3,selected,h.dco[idx+1]);
    return true;
}
} // namespace

extern "C" bool iq_tx_set_bank(unsigned bank){
    if(prepared || (bank!=1 && bank!=2))return false;
    selected=bank;
    return true;
}
extern "C" unsigned iq_tx_bank(void){return selected;}
extern "C" unsigned iq_tx_limit(void){return prepared?unsigned(h.limit):0u;}
extern "C" uint64_t iq_tx_lo_hz(void){return lo;}
extern "C" unsigned iq_tx_rf(void){return rfGain;}
extern "C" unsigned iq_tx_bb(void){return bbGain;}
extern "C" unsigned iq_tx_atten8(void){return coarse8;}
extern "C" bool iq_tx_hybrid(bool enable){
    if(prepared||debug||h.live)return false;
    hybrid=enable;
    return true;
}
extern "C" bool iq_tx_is_hybrid(void){return hybrid;}
extern "C" const char *iq_tx_error(void){return h.timeout?"TX_PBUS_TIMEOUT":failure;}
extern "C" bool IRAM_ATTR iq_tx_ok(void){return h.live&&!h.timeout;}
extern "C" void IRAM_ATTR iq_tx_write(int i,int q){
    if(h.live)pair(i,q);
}

extern "C" bool iq_tx_prepare(uint64_t hz,unsigned apwr){
    iq_tx_release();
    h={};lo=0;rfGain=bbGain=0;coarse8=0;
    if(hz<2401000000ULL||hz>2482500000ULL||apwr>isb::txApwrMax)
        return fail("TX_RANGE");
    if(e32_radio_init()!=ESP_OK)return fail("TX_INIT");
    if(REG_READ(PS)&Busy)return fail("TX_PBUS_BUSY");
    rom_set_txclk_en(0);
    e32_radio_idle();
    const esp_err_t tuned=e32_radio_tune(uint32_t(hz));
    rom_set_txclk_en(0);
    if(REG_READ(PS)&Busy)return fail("TX_PBUS_BUSY");
    e32_radio_idle();
    rom_pbus_workmode();
    if(tuned!=ESP_OK)return fail("TX_TUNE");
    if(e32_radio_set_frequency_only(uint32_t(hz)-20000u)!=ESP_OK)return fail("TX_LO");
    lo=e32_radio_frequency_hz();
    if(lo>hz || hz-lo<19500u || hz-lo>20500u)return fail("TX_LO");
    if(!muted())return fail("TX_NOT_MUTED");
    savedPC=REG_READ(PC);
    savedControl=REG_READ(Control);
    if(savedPC&(Force|Strobe))return fail("TX_PBUS_BUSY");

    // Start at the S3 txcal_debuge_mode() row. Retain native BB and
    // the corresponding four DCO values. Only the residual attenuation
    // (APWR - coarse8) is applied by the DSP before quantization.
    const unsigned stage=phy_param[0x20c];
    if(stage>=stages)return fail("TX_STAGE");
    bbGain=phyWord(32u+2u*stage);
    planRf(stage,apwr);
    const unsigned row=rom_txbbgain_to_index(bbGain);
    if(rfGain>127u||bbGain>511u||row>4u)return fail("TX_GAIN");
    const uint8_t *p=phy_param+0x124u+8u*row;
    for(unsigned k=0;k<4;++k){
        h.dco[k]=uint16_t(p[2*k])|(uint16_t(p[2*k+1])<<8);
        if(h.dco[k]>511u)return fail("TX_DCO");
    }
    h.limit=255;
    for(unsigned k=0;k<2;++k){
        const int v=h.dco[2*(selected-1)+k];
        if(v<h.limit)h.limit=v;
        if(511-v<h.limit)h.limit=511-v;
    }
    if(h.limit<16)return fail("TX_HEADROOM");
    prepared=true;
    failure="OK";
    return true;
}

extern "C" bool iq_tx_probe(void){
    if(!prepared||debug||h.timeout)return fail("TX_STATE");
    if(!acquire())return fail("TX_PBUS_MODE");
    if(!powerDown() || !muted() || (rom_pbus_rd(5,1)&511u))
        return fail("TX_PROBE_POWER");
    if(!centers())return fail("TX_DCO_READBACK");
    const unsigned k=2*(selected-1),x=h.dco[k],y=h.dco[k+1];
    // Distinct excursions avoid falsely accepting a stale read of either axis.
    if(!pair(1,2)||!readPair(selected,x+1,y-2)||!pair(-2,-1)||
       !readPair(selected,x-2,y+1)||!pair(0,0)||!readPair(selected,x,y))
        return fail("TX_IQ_READBACK");
    restoreBus();
    if(!muted() || (REG_READ(PC)&(Force|Strobe)))return fail("TX_PROBE_EXIT");
    return true;
}

extern "C" bool iq_tx_key(void){
    if(!iq_tx_probe())return false;
    if(!acquire())return fail("TX_PBUS_MODE");
    // Bounded equivalent of S3 libphy's rom_pbus_xpd_tx_on() with the
    // calibrated DCO and PA/BB. Keep both TX clocks off until readback.
    if(!centers() || !post(command(0,1,1)) || !post(command(1,1,124)) ||
       !post(command(1,2,bbGain)) || !post(command(4,1,127)) ||
       !post(command(5,1,rfGain)) || !post(command(4,2,0)) ||
       !centers())return fail("TX_DCO_KEY");
    if(!forced() || !muted() || (rom_pbus_rd(5,1)&511u)!=rfGain ||
       (rom_pbus_rd(1,2)&511u)!=bbGain)return fail("TX_GAIN_READBACK");
    rom_set_txclk_en(1);
    if(!tonesOff() || !forced() || (REG_READ(PS)&(Busy|TxClock))!=TxClock)
        return fail("TX_REGISTER");
    h.live=true;
    return true;
}

extern "C" void iq_tx_off(void){
    h.live=false;
    if(!prepared && !debug)return;
    rom_set_txclk_en(0);
    if(!debug)return;
    if(!h.timeout && !(REG_READ(PS)&Busy) && forced()){
        if(!powerDown() || !centers())failure="TX_RESTORE";
    }else if(REG_READ(PS)&Busy)h.timeout=true;
    restoreBus();
    rom_set_txclk_en(0);
    if(!muted() || (REG_READ(PC)&(Force|Strobe)))failure="TX_SHUTDOWN";
}
extern "C" void iq_tx_release(void){
    iq_tx_off();
    prepared=false;
}
