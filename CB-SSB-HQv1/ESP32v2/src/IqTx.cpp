/* SPDX-License-Identifier: GPL-3.0-or-later
 * Original ESP32 (Xtensa LX6), direct complex modulation through the
 * calibrated TX DC controls. Derived from V16 ESP32v4/e32_tx_radio.cpp
 * and Arduino 3.3.12 libphy.a, SHA256
 * c2521071695734afa8f6f1ca3d3b604a1d08dd63fe52060449a11cfe8bac5740.
 *
 * ram_pbus_force_test: 0x3ff46094 [16:15] bank, [14:6] code, [5:2]
 * destination, [1] strobe, [0] force. 0x3ff460a0 bit 31 busy.
 * ram_txdc_cal_v70: dest 2,3 in banks 1 then 2. Bank 2 starts at
 * midscale while bank 1 is calibrated. The four 9-bit results are
 * stored in that order for each BB setting. Actual RF polarity and
 * usable linear range require verification on the target hardware.
 */
#include "IqTx.h"
#include "e32_radio.h"
#include "TxLevel.h"
#include "esp_idf_version.h"
#include "soc/soc.h"
#include "dport_access.h"

#if !CONFIG_IDF_TARGET_ESP32 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5)
#error "Classic ISB requires ESP32 Dev Module with Arduino-ESP32 3.3.12"
#endif

extern "C" {
extern void **g_phyFuns;
extern uint32_t chip7_sleep_params[];
extern uint16_t tx_rf_ana_gain[2];
void rom_pbus_xpd_tx_off(void);
unsigned rom_pbus_rd(unsigned dest, unsigned bank);
unsigned ram_txbbgain_to_index(unsigned gain);
}

namespace {
constexpr uint32_t PC=0x3ff46094u, Control=0x3ff4609cu, PS=0x3ff460a0u;
constexpr uint32_t Busy=1u<<31, TxClock=3u<<16, Strobe=2u, Force=1u;
constexpr uint32_t T1=0x600060b8u, T2=0x600060bcu, Gate=1u<<18;
constexpr uint32_t Retain=0xfffe0001u;
struct Saved {uint32_t pc,control,t1,t2;};
static Saved saved;
static uint32_t lo;
static uint16_t rfGain,bbGain;
static unsigned coarse8;
static bool hybrid=true;
// Classic 3.3.12 correct_rf_ana_gain_new, also used by ESP32v4 FM.
// tx_gain_table_set uses the same quarter-dB offsets as target_power_backoff.
// Express them here in APWR units. Last native sentinel is not a gain stage.
// For conducted calibration replace the relative levels, keeping code order.
// These are nominal differences, not output power in dBm.
struct RfStage { uint8_t code; int16_t level8; };
constexpr RfStage stages[]={
    {0x7f, 20},{0x6f, 10},{0x5f, 0},{0x7a,-16},
    {0x5a,-36},{0x69,-50},{0x75,-68},{0x55,-88},
    {0x74,-110},{0x54,-130},{0x44,-142},{0x60,-168},
    {0x40,-192},{0x20,-226},{0x10,-254},{0x00,-302}
};
constexpr unsigned stageCount=sizeof(stages)/sizeof(stages[0]);
constexpr bool validStages(){
    for(unsigned k=0;k<stageCount;k++){
        if(stages[k].code>127 || (k && stages[k-1].level8<=stages[k].level8))return false;
        for(unsigned j=0;j<k;j++)if(stages[j].code==stages[k].code)return false;
    }
    return true;
}
static_assert(validStages(),"Classic RF calibration order or code");
static bool planRf(unsigned native,unsigned apwr){
    // Never raise the PA above the PHY-selected stage. A small residual
    // goes to the DSP. BB and its matching DC row stay coupled throughout.
    unsigned start=0;
    while(start<stageCount && stages[start].code!=native)++start;
    if(start==stageCount)return false;
    rfGain=native;
    coarse8=0;
    if(!hybrid)return true;
    for(unsigned n=start+1;n<stageCount;n++){
        const unsigned loss=unsigned(stages[start].level8-stages[n].level8);
        if(loss>apwr)break;
        rfGain=stages[n].code;
        coarse8=loss;
    }
    return true;
}
static unsigned selected=1;
static bool prepared,debug;
static const char *failure="TX_IDLE";
struct Hot {
    uint32_t base,x0,y0;
    uint16_t dco[4];
    int limit;
    bool live,timeout;
};
static DRAM_ATTR Hot h;
#define TX_INLINE inline __attribute__((always_inline))
TX_INLINE void syncBus(){asm volatile("memw":::"memory");}
TX_INLINE unsigned tick(){unsigned c;asm volatile("rsr.ccount %0":"=a"(c));return c;}
TX_INLINE void store(uint32_t addr,uint32_t value){
    _DPORT_REG_WRITE(addr,value);
    syncBus();
}
// The other core is stalled for every call, including the short setup
// probe. No SDK lock, flash access or unbounded status loop in here.
TX_INLINE bool post(uint32_t word){
    store(PC,word|Strobe);
    const unsigned start=tick();
    while(_DPORT_REG_READ(PS)&Busy){
        if(tick()-start>=480u){
            store(PC,word);
            // Disable TX clocks and release the PBUS override even if the
            // peripheral stops replying. Do not call the PHY while parked.
            store(PS,_DPORT_REG_READ(PS)&~(Busy|TxClock));
            store(PC,word&~Force);
            h.timeout=true;
            h.live=false;
            return false;
        }
    }
    store(PC,word);
    return true;
}
TX_INLINE uint32_t command(unsigned dest,unsigned bank,unsigned value){
    return h.base|(bank<<15)|(dest<<2)|(value<<6);
}
TX_INLINE bool pair(int i,int q){
    // The DSP quantizer already clips symmetrically. Bound inputs at this
    // API as well, to prevent overflow into the bank field.
    const int span=h.limit;
    i=i>span?span:i< -span?-span:i;
    q=q>span?span:q< -span?-span:q;
    const uint32_t x=h.x0+uint32_t(i*64);
    const uint32_t y=h.y0-uint32_t(q*64);
    return post(x)&&post(y);
}
static bool IRAM_ATTR readPair(unsigned bank,unsigned x,unsigned y){
    return (rom_pbus_rd(2,bank)&511u)==x && (rom_pbus_rd(3,bank)&511u)==y;
}
static bool IRAM_ATTR applyCenters(){
    for(unsigned k=0;k<4;++k){
        if(!post(command(2u+(k&1u),1u+(k>>1),h.dco[k])))return false;
    }
    return true;
}
static bool IRAM_ATTR profileMatches(unsigned rf,unsigned bb){
    return (rom_pbus_rd(5,1)&511u)==rf && (rom_pbus_rd(1,2)&511u)==bb &&
           readPair(1,h.dco[0],h.dco[1]) && readPair(2,h.dco[2],h.dco[3]);
}
// Called with the PHY idle, TX clock off and the peer parked. Exercise
// only the chosen TXDC pair. Never call prime(), the PA or PHY debug path.
static bool IRAM_ATTR __attribute__((noinline)) mutedPair(unsigned bank,uint32_t pc){
    if((_DPORT_REG_READ(PS)&(Busy|TxClock)) ||
       (_DPORT_REG_READ(PC)&(Strobe|Force)))return false;
    h.base=(pc&Retain)|Force;
    store(PC,pc|Force);
    const unsigned oldX=rom_pbus_rd(2,bank)&511u,oldY=rom_pbus_rd(3,bank)&511u;
    const unsigned x=h.dco[2*(bank-1)],y=h.dco[2*(bank-1)+1];
    h.x0=command(2,bank,x);
    h.y0=command(3,bank,y);
    const bool changed=pair(1,1)&&readPair(bank,x+1,y-1)&&pair(0,0)&&readPair(bank,x,y);
    const bool restored=!h.timeout && post(command(2,bank,oldX)) &&
                        post(command(3,bank,oldY)) && readPair(bank,oldX,oldY);
    store(PC,pc&~(Strobe|Force));
    return changed && restored && !(_DPORT_REG_READ(PS)&(Busy|TxClock));
}
// Probe the selected bank with the clock disabled, then read both axes
// back at center. Guard against a stale read that happens to equal zero.
static bool IRAM_ATTR __attribute__((noinline)) prime(unsigned bank,unsigned rf,unsigned bb){
    // ram_pbus_xpd_tx_on for the normal Wi-Fi gain (RF bit 8 clear).
    // Keep the PA gain write until after the bounded register test.
    if(!post(command(0,1,1))||!post(command(1,1,124)))return false;
    for(unsigned k=0;k<4;++k)
        if(!post(command(2u+(k&1u),1u+(k>>1),256)))return false;
    if(!post(command(1,2,bb))||!applyCenters())return false;
    const unsigned x=h.dco[2*(bank-1)],y=h.dco[2*(bank-1)+1];
    const bool changed=pair(1,1)&&readPair(bank,x+1,y-1);
    if(h.timeout)return false;
    if(!pair(0,0)||!readPair(bank,x,y)||!changed)return false;
    return post(command(4,1,127))&&post(command(5,1,rf))&&profileMatches(rf,bb);
}
static void clockEnable(unsigned on){
    ((void (*)(unsigned))g_phyFuns[0x3cu/4u])(on);
}
static bool fail(const char *msg){
    failure=msg;
    iq_tx_release();
    return false;
}
} // namespace

extern "C" bool iq_tx_hybrid(bool enable){
    if(prepared || debug)return false;
    hybrid=enable;
    return true;
}
extern "C" bool iq_tx_is_hybrid(void){return hybrid;}

extern "C" bool iq_tx_set_bank(unsigned bank){
    if(prepared || (bank!=1 && bank!=2))return false;
    selected=bank;
    return true;
}
extern "C" unsigned iq_tx_bank(void){return selected;}
extern "C" unsigned iq_tx_limit(void){return prepared?unsigned(h.limit):0u;}
extern "C" unsigned iq_tx_rf(void){return rfGain;}
extern "C" unsigned iq_tx_bb(void){return bbGain;}
extern "C" unsigned iq_tx_atten8(void){return coarse8;}
extern "C" uint64_t iq_tx_lo_hz(void){return lo;}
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
    if(DPORT_REG_READ(PS)&Busy)return fail("TX_PBUS_BUSY");
    e32_radio_idle();
    if(e32_radio_tune(uint32_t(hz))!=ESP_OK)return fail("TX_TUNE");
    e32_radio_idle();
    if(!g_phyFuns||!g_phyFuns[0x3cu/4u]||!g_phyFuns[0xc0u/4u]||
       !g_phyFuns[0x11cu/4u]||!g_phyFuns[0x124u/4u])return fail("TX_ABI");
    saved={DPORT_REG_READ(PC),DPORT_REG_READ(Control),DPORT_REG_READ(T1),DPORT_REG_READ(T2)};
    if((saved.pc&(Force|Strobe))||(DPORT_REG_READ(PS)&Busy))return fail("TX_PBUS_BUSY");
    if((saved.t1|saved.t2)&Gate)return fail("TX_NCO_BUSY");
    prepared=true;
    // Derive RF/BB and DCO from the same channel calibration as the
    // stock txcal_debuge_mode(0). Never start a calibration tone or
    // rewrite the SDK gain table. Retain the channel's calibrated BB.
    if(!planRf(tx_rf_ana_gain[0],apwr))return fail("TX_RF_STAGE");
    bbGain=tx_rf_ana_gain[1];
    const unsigned row=ram_txbbgain_to_index(bbGain);
    if(rfGain>127||bbGain>511||row>4)return fail("TX_GAIN");
    const uint8_t *p=reinterpret_cast<const uint8_t*>(chip7_sleep_params)+12u+8u*row;
    for(unsigned k=0;k<4;++k){
        h.dco[k]=uint16_t(p[2*k])|(uint16_t(p[2*k+1])<<8);
        if(h.dco[k]>511)return fail("TX_DCO");
    }
    h.limit=255;
    for(unsigned k=0;k<2;++k){
        const int v=h.dco[2*(selected-1)+k];
        if(v<h.limit)h.limit=v;
        if(511-v<h.limit)h.limit=511-v;
    }
    if(h.limit<16)return fail("TX_HEADROOM");
    if(e32_radio_set_frequency_only(uint32_t(hz)-20000u)!=ESP_OK)return fail("TX_LO");
    lo=e32_radio_frequency_hz();
    if(lo>hz || hz-lo<19500u || hz-lo>20500u)return fail("TX_LO");
    failure="OK";
    return true;
}
extern "C" bool iq_tx_probe(void){
    if(!prepared||debug||h.live||h.timeout)return fail("TX_STATE");
    clockEnable(0);
    if(((DPORT_REG_READ(T1)|DPORT_REG_READ(T2))&Gate)||
       (DPORT_REG_READ(PS)&(Busy|TxClock)))return fail("TX_PROBE_CLOCK");
    DPORT_STALL_OTHER_CPU_START();
    const bool checked=mutedPair(selected,saved.pc);
    DPORT_STALL_OTHER_CPU_END();
    if(!checked||((DPORT_REG_READ(T1)|DPORT_REG_READ(T2))&Gate)||
       (DPORT_REG_READ(PC)&(Force|Strobe))||
       (DPORT_REG_READ(PS)&(Busy|TxClock)))return fail("TX_PROBE_DCO");
    return true;
}
extern "C" bool iq_tx_key(void){
    if(!prepared||debug||h.timeout)return fail("TX_STATE");
    clockEnable(0);
    ((void (*)(void))g_phyFuns[0xc0u/4u])();
    debug=true;
    const uint32_t cfg=DPORT_REG_READ(PC);
    if((cfg&(Force|Strobe))!=Force || (DPORT_REG_READ(PS)&(Busy|TxClock)) ||
       ((DPORT_REG_READ(T1)|DPORT_REG_READ(T2))&Gate))
        return fail("TX_PBUS_MODE");
    h.base=cfg&Retain;
    h.x0=command(2,selected,h.dco[2*(selected-1)]);
    h.y0=command(3,selected,h.dco[2*(selected-1)+1]);
    DPORT_STALL_OTHER_CPU_START();
    const bool checked=prime(selected,rfGain,bbGain);
    DPORT_STALL_OTHER_CPU_END();
    if(!checked)return fail("TX_PROFILE_READBACK");
    clockEnable(1);
    ((void (*)(void))g_phyFuns[0x11cu/4u])();
    if(((DPORT_REG_READ(T1)|DPORT_REG_READ(T2))&Gate)||
       (DPORT_REG_READ(PC)&(Force|Strobe))!=Force||
       (DPORT_REG_READ(PS)&(Busy|TxClock))!=TxClock)
        return fail("TX_REGISTER");
    DPORT_STALL_OTHER_CPU_START();
    const bool retained=profileMatches(rfGain,bbGain);
    DPORT_STALL_OTHER_CPU_END();
    if(!retained || (DPORT_REG_READ(PC)&(Force|Strobe))!=Force ||
       (DPORT_REG_READ(PS)&(Busy|TxClock))!=TxClock)
        return fail("TX_PROFILE_CHANGED");
    h.live=true;
    return true;
}
extern "C" void iq_tx_off(void){
    h.live=false;
    if(!debug)return;
    clockEnable(0);
    if(!h.timeout&&!(DPORT_REG_READ(PS)&Busy)){
        DPORT_STALL_OTHER_CPU_START();
        const bool restored=applyCenters();
        DPORT_STALL_OTHER_CPU_END();
        if(!restored)failure="TX_RESTORE";
    }
    if(!(DPORT_REG_READ(PS)&Busy)){
        rom_pbus_xpd_tx_off();
        ((void (*)(void))g_phyFuns[0x124u/4u])();
        rom_pbus_xpd_tx_off();
    }else{
        h.timeout=true;
        REG_WRITE(PC,saved.pc&~(Force|Strobe));
    }
    clockEnable(0);
    debug=false;
}
extern "C" void iq_tx_release(void){
    iq_tx_off();
    if(!prepared)return;
    REG_WRITE(T1,saved.t1&~Gate);
    REG_WRITE(T2,saved.t2&~Gate);
    REG_WRITE(PC,saved.pc&~(Force|Strobe));
    const uint32_t bit=1u<<27;
    REG_WRITE(Control,(DPORT_REG_READ(Control)&~bit)|(saved.control&bit));
    syncBus();
    prepared=false;
}
