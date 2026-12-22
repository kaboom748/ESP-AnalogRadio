/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-C6 dual AM, shared fractional NCO command and paired ASK.
 * Based on CB_V16/ESP32C6v4/src/c6_tx_radio.cpp. Its C6 coarse stages,
 * raw APWR, gain convention and K8..K11 grid are unchanged.
 * Arduino-ESP32 3.3.12 / IDF 5.5.5, C6 libphy SHA-256
 * fdba95c59c03560620c399f43a72a16230a8ab6fced172f3103ac6a29c36f43a.
 */
#include "NcoRadio.h"
#include "c6_radio.h"
#include "esp_idf_version.h"
#include "esp_rom_sys.h"
#include "soc/soc.h"

#if !CONFIG_IDF_TARGET_ESP32C6 || ESP_IDF_VERSION != ESP_IDF_VERSION_VAL(5,5,5)
#error "Use ESP32C6 Dev Module with Arduino-ESP32 3.3.12"
#endif

extern "C" {
extern uint8_t phy_param[];
void RFChannelSel(uint16_t,int8_t);
int rfpll_cap_correct_new(unsigned);
void phy_set_freq(unsigned,int);
void set_txclk_en(unsigned);
void pbus_debugmode(void);
void ram_pbus_xpd_tx_on(unsigned,unsigned);
void rom_pbus_xpd_tx_off(void);
void pbus_set_dco(const uint16_t *);
unsigned rom_pbus_rd(unsigned,unsigned);
void txcal_work_mode(void);
unsigned rom_chip_i2c_readReg(unsigned,unsigned,unsigned);
void rom_chip_i2c_writeReg(unsigned,unsigned,unsigned,unsigned);
void wifi_get_tx_tab(unsigned,int8_t*,uint16_t*,uint16_t*,unsigned);
unsigned txbbgain_to_index(unsigned);
}

namespace nco {
Stage stage{};
DRAM_ATTR Registers words;
namespace {
constexpr uint32_t Tone1=0x600a0420u,Tone2=0x600a0424u,Fraction=0x600a042cu;
constexpr uint32_t Mux=0x600a0414u,ConstantI=0x600a0418u,ConstantQ=0x600a041cu;
constexpr uint32_t Gate=1u<<18,FineMode=1u<<29,Fields=0x0fffffffu;
constexpr uint32_t CheckMask=Gate|FineMode|(0xffu<<10)|3u;
static_assert(C6_SYNC_MIN_K==8 && C6_SYNC_MAX_K==11 && C6_SYNC_CODE_COUNT==4);
constexpr uint16_t NativeRf[]={63,63,47,39,31,23,14,13,12,7,5,3,2,1,0,0};
constexpr uint16_t NativeBb[]={128,0,0,0,0,0,0,0,0,0,0,0,0,0,128,0};
constexpr int16_t NativePower[]={34,26,20,15,9,0,-16,-22,-28,-35,-45,-59,-69,-83,-99,-107};
constexpr int ToneMargin=12;
struct Saved {uint32_t first,second,fraction,mux,i,q;};
Saved saved;
alignas(4) uint16_t dco[4];
bool owned,debug;
inline void fence(){asm volatile("fence iorw,iorw":::"memory");}

bool fail(const char *reason){
    stage.reason=reason;
    release();
    return false;
}
bool plan(){
    int8_t digital[32]={};
    uint16_t bb[32]={},rf[32]={};
    wifi_get_tx_tab(stage.channel,digital,bb,rf,0u);
    if(!rf[0] || (rf[0]>63u && rf[0]<448u) || rf[0]>511u)return false;
    int offset=0;
    bool found=false;
    for(unsigned n=0;n<16;++n){
        if(NativeRf[n]==(rf[0]&63u) && NativeBb[n]==bb[0]){
            offset=int(digital[0])+NativePower[n];
            found=true;
            break;
        }
    }
    if(!found)return false;
    // FM v4 uses a raw attenuation index. Do not attenuate the PCM again.
    const int baseline=offset-NativePower[0]+ToneMargin;
    unsigned row=0;
    for(unsigned n=0;n<16;++n){
        if(baseline+int(stage.apwr)+NativePower[n]-offset>=ToneMargin)row=n;
    }
    const int attenuation=baseline+int(stage.apwr)+NativePower[row]-offset;
    if(attenuation<ToneMargin || attenuation>127)return false;
    stage.rf=NativeRf[row];
    stage.bb=NativeBb[row];
    stage.baseAsk=unsigned(attenuation);
    stage.dcIndex=txbbgain_to_index(stage.bb);
    if(stage.dcIndex>1u)return false;
    const uint8_t *p=phy_param+0xa8u+8u*stage.dcIndex;
    unsigned used=0;
    for(unsigned n=0;n<4;++n){
        dco[n]=uint16_t(p[2*n])|(uint16_t(p[2*n+1])<<8);
        used|=dco[n];
    }
    return used!=0 && used<=511;
}
bool staged(){
    const auto &w=words.ask[stage.baseAsk];
    return !((REG_READ(Tone1)^w.first)&CheckMask) &&
           !((REG_READ(Tone2)^w.second)&CheckMask) &&
           !((REG_READ(Fraction)^words.fraction[C6_SYNC_INITIAL_K-C6_SYNC_MIN_K])&15u) &&
           (REG_READ(Mux)&3u)==3u;
}
} // namespace

bool prepare(uint32_t center,unsigned apwr){
    if(owned && !release())return false;
    stage={};
    stage.apwr=apwr;
    if(center<2401000000u || center>2482500000u || apwr>191u)return fail("TX_RANGE");
    if(c6_radio_init()!=ESP_OK)return fail("TX_INIT");
    c6_radio_idle();
    saved={REG_READ(Tone1),REG_READ(Tone2),REG_READ(Fraction),REG_READ(Mux),
           REG_READ(ConstantI),REG_READ(ConstantQ)};
    if((saved.first|saved.second)&Gate)return fail("TX_NCO_BUSY");
    owned=true;
    rom_pbus_xpd_tx_off();
    set_txclk_en(0u);
    int ch=int((int64_t(center)-2407000000LL+2500000LL)/5000000LL);
    stage.channel=ch<1 ? 1u : ch>13 ? 13u : unsigned(ch);
    // Select the vendor calibration channel without starting a test carrier.
    RFChannelSel(uint16_t(stage.channel),0);
    if(phy_param[10]){
        for(unsigned n=0;n<10;++n){
            esp_rom_delay_us(20);
            if(!rfpll_cap_correct_new(phy_param[9]))break;
        }
    }
    stage.nativeRf=phy_param[18];
    if(!plan())return fail("TX_TABLE");
    if(stage.baseAsk>=127u)return fail("TX_ASK_RANGE");
    stage.calibrated=true;
    // Native K9.5 offset is 371093.75 Hz. Apply 1 kHz rounding only once.
    const uint32_t khz=c6_sync_lo_khz(center);
    stage.loHz=khz*1000u;
    const unsigned route=rom_chip_i2c_readReg(0x62u,1u,16u);
    if(route&8u)rom_chip_i2c_writeReg(0x62u,1u,16u,route&~8u);
    phy_set_freq(khz/1000u,int(khz%1000u));
    const uint32_t fixed=FineMode|Gate|(C6_SYNC_MIN_K>>2);
    const uint32_t first=(REG_READ(Tone1)&~Fields)|fixed;
    const uint32_t second=(REG_READ(Tone2)&~Fields)|fixed;
    const uint32_t fraction=REG_READ(Fraction)&~15u;
    for(unsigned j=0;j<C6_SYNC_CODE_COUNT;++j)words.fraction[j]=fraction|j|(j<<2);
    for(unsigned a=0;a<128;++a){
        const uint32_t gain=uint32_t(uint8_t(0u-a))<<10;
        words.ask[a]={first|gain,second|gain};
    }
    REG_WRITE(Mux,REG_READ(Mux)|3u);
    REG_WRITE(ConstantI,0u);REG_WRITE(ConstantQ,0u);
    fence();
    write(words.fraction[C6_SYNC_INITIAL_K-C6_SYNC_MIN_K],words.ask[stage.baseAsk]);
    if(!staged())return fail("TX_STAGE");
    stage.reason="OK";
    return true;
}

bool key(){
    if(!owned || debug || !staged())return fail("TX_STATE");
    pbus_debugmode();
    debug=true;
    ram_pbus_xpd_tx_on(stage.rf,stage.bb);
    pbus_set_dco(dco);
    set_txclk_en(1u);
    stage.rfWord=rom_pbus_rd(5,1)&511u;
    stage.bbWord=rom_pbus_rd(1,2)&511u;
    if(stage.rfWord!=448u+stage.rf || stage.bbWord!=stage.bb)return fail("TX_READBACK");
    for(unsigned n=0;n<4;++n){
        if((rom_pbus_rd(2+(n&1u),1+(n>>1))&511u)!=dco[n])return fail("TX_DCO");
    }
    if(!staged() || (rom_chip_i2c_readReg(0x62u,1u,16u)&8u))return fail("TX_REGISTER");
    REG_WRITE(Mux,REG_READ(Mux)&~3u);
    fence();
    if(REG_READ(Mux)&3u)return fail("TX_MUX");
    stage.checked=stage.started=true;
    return true;
}

void IRAM_ATTR mute(){
    // Select the staged zero constants before unmasking interrupts.
    REG_WRITE(Mux,REG_READ(Mux)|3u);
    fence();
}
bool release(){
    if(!owned)return true;
    // Disconnect both branches before closing the clock and PA.
    mute();
    set_txclk_en(0u);
    rom_pbus_xpd_tx_off();
    REG_WRITE(Tone1,REG_READ(Tone1)&~Gate);
    REG_WRITE(Tone2,REG_READ(Tone2)&~Gate);
    if(debug){
        txcal_work_mode();
        rom_pbus_xpd_tx_off();
        set_txclk_en(0u);
        debug=false;
    }
    REG_WRITE(Tone1,saved.first&~Gate);
    REG_WRITE(Tone2,saved.second&~Gate);
    REG_WRITE(Fraction,saved.fraction);
    REG_WRITE(ConstantI,saved.i);
    REG_WRITE(ConstantQ,saved.q);
    REG_WRITE(Mux,saved.mux);
    fence();
    stage.released=REG_READ(Tone1)==(saved.first&~Gate) &&
                   REG_READ(Tone2)==(saved.second&~Gate) &&
                   REG_READ(Fraction)==saved.fraction && REG_READ(Mux)==saved.mux &&
                   REG_READ(ConstantI)==saved.i && REG_READ(ConstantQ)==saved.q;
    owned=false;
    if(!stage.released)stage.reason="TX_RESTORE";
    return stage.released;
}
} // namespace nco
