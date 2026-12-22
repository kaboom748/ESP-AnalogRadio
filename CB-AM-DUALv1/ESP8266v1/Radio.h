// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "Stream.h"
#include "RadioClock.h"
extern "C" {
  void rom_set_txclk_en(int);
  uint8_t rom_set_ana_inf_tx_scale(uint8_t);
}
namespace isb {
constexpr uint32_t LO_MIN=2401000000u, LO_MAX=2482500000u;
// Both tone generators use K2 at 160 MHz APB. The stereo reference
// is halfway between the two AM carriers. Mono is centered on the dial.
constexpr int IF_TX_HZ=312500;
constexpr unsigned txApwrMax=191;
static bool safeBoard;
struct TxProfile {
  unsigned apwr,rf,analog;
  bool checked,restored;
};
static TxProfile txProfile;
static HOT bool quiet(){
  return !((rd(T1)|rd(T2)|rd(T3))&GATE) && !(rd(PC)&2) && !(rd(PS)&DONE)
    && !(rd(0x3ff20e20)&0x80000000u) && !rd(0x3ff20e28);
}
static unsigned crystal,sdm0,sdm1,qualifiedSDM;
static unsigned sdm(){return ir(99,0,3)*65536u+ir(99,0,4)*256u+ir(99,0,5);}
constexpr int IF_RX_HZ=388000;
static bool tune(uint32_t hz,bool receive=false){
  // V16 tuning. Account for the tuning residue in the RX DSP only.
  const int64_t wanted=hz; // RX fine is already included for reception only.
  int intermediate=receive?IF_RX_HZ:IF_TX_HZ;
  int64_t lo=wanted-intermediate;
  int ch=int((lo-2407000000LL+2500000)/5000000);
  ch=ch<1?1:ch>13?13:ch;
  int mhz=2407+ch*5;
  int64_t d=(lo-int64_t(mhz)*1000000)*1024;
  int off=int((d+(d<0?-500000:500000))/1000000);

  if(wifi_fpm_get_sleep_type()!=NONE_SLEEP_T){wifi_fpm_do_wakeup();wifi_fpm_close();}
  wifi_station_set_reconnect_policy(false);
  if(!wifi_set_opmode_current(STATION_MODE))return false;
  wifi_station_disconnect();delay(30);wifi_station_disconnect();
  if(!wifi_set_sleep_type(NONE_SLEEP_T) || (wifi_get_channel()!=ch && !wifi_set_channel(ch)))return false;
  delay(40);
  if(wifi_get_channel()!=ch || wifi_get_opmode()!=STATION_MODE ||
     wifi_station_get_connect_status()!=STATION_IDLE || uint32_t(g_phyFuns)!=0x3fffc734u)return false;
  crystal=chip6_phy_init_ctrl[1]; sdm0=sdm();
  // Check the stock channel SDM word before assuming selector 1 (26 MHz).
  // chip6_phy_init_ctrl[1] is diagnostic only. It was 0xfe on the test board.
  const int nominal=int(int64_t(mhz)*262144/78)-2097152;
  // On a repeated PTT the SDK may retain the fractional tune from the
  // previous session. Accept only an exact match with our last verified word.
  if(ioBad || (abs(int(sdm0)-nominal)>96 && (!qualifiedSDM || sdm0!=qualifiedSDM)))return false;
  set_rf_freq_offset(1,mhz,off);
  sdm1=sdm();
  // Derive the residual IF from actual SDM, including its quantization.
  // LO_Hz = (SDM + 2^21) * 78,000,000 / 2^18 for a nominal 26 MHz clock.
  int64_t rem=wanted*262144-int64_t(sdm1+2097152)*78000000;
  if(llabs(rem-int64_t(intermediate)*262144)>int64_t(1300)*262144)return false;
  // E20 restarts the four-phase projection at each trigger. Include
  // the entire IF in the phase step, including 400 kHz mod 48 kHz.
  if(receive){
    rxStep=uint32_t((rem*16384+(rem<0?-24000:24000))/48000);
  }
  if(!(ir(98,1,7)&128) || !quiet() || ioBad)return false;
  qualifiedSDM=sdm1;
  return true;
}
// As in WemosV16SoloOpt V3, write the two matching tone words back
// to back. This is a common deadline, not an atomic hardware latch.
static FAST void ncoPairWrite(unsigned a,unsigned b){
  __asm__ volatile("s32i %0,%2,0\n\ts32i %1,%2,4\n\tmemw"
      :: "a"(a), "a"(b), "a"(T1):"memory");
}
static HOT void timedTx(unsigned first,unsigned second,bool testOnly){
  // No SDK or flash access while boosted. The gates stay closed until
  // the host has delivered contiguous PCMT records under credit control.
  if(!quiet() || !txClock.enter() || !quiet() || !(ir(98,1,7)&128u) || ioBad)
    stream.err=RF_SETUP;
  else if(!testOnly && stream.prime()){
    if(!quiet() || !(ir(98,1,7)&128u) || ioBad)stream.err=RF_SETUP;
    else stream.run(first,second);
  }
  if(!testOnly)ncoPairWrite(first&~GATE,second&~GATE);
  txClock.leave();
  if(txClock.error || !txClock.restored)stream.err=RF_SETUP;
}

static void transmit(uint32_t hz,unsigned apwr,bool mono,bool testOnly=false){
  memset(&txClock,0,sizeof txClock);
  memset(&stream,0,sizeof stream);
  memset(&dsp,0,sizeof dsp);
  dsp.monoTx=mono;
  dsp.minAsk=127;
  txProfile={apwr,0,0,false,false};
  ioBad=0;
  Serial.flush();
  const bool valid=safeBoard && hz>=LO_MIN && hz<=LO_MAX-(mono?0u:24000u)
    && apwr<=txApwrMax && quiet();
  if(valid && tune(hz+(mono?0u:12000u)) && quiet() && !ioBad){
    memcpy(stream.prefix,"OK PCM CREDIT ",15);
    memcpy(stream.grant+15,stream.prefix,14);
    Serial.flush();ESP.wdtFeed();ESP.wdtDisable();
    const unsigned ps=xt_rsil(15);
    const unsigned mac=rd(MAC),rx=rd(RX);
    wr(MAC,0);wr(RX,rx|(1u<<27));wr(UCLR,0xffff);
    if(testOnly){
      // CLOCKTEST never enables TXCLK, changes TX gain or opens a gate.
      timedTx(0,0,true);
      txProfile.restored=quiet() && txClock.restored;
    }else{
      const unsigned pc=rd(PC),one=rd(T1),two=rd(T2),third=rd(T3);
      wr(PC,pc|1u);
      const uint8_t saved=ir(119,0,9);
      const unsigned ids[4]={2,7,1,6},preset[4]={1,95,127,127};
      unsigned back[4];
      for(unsigned j=0;j<4;++j)back[j]=pbget(ids[j],1);
      bool ok=!ioBad && quiet();
      for(unsigned j=0;j<4&&ok;++j)
        ok=pbput(ids[j],1,preset[j]) && pbget(ids[j],1)==preset[j];
      // ASK=0, K2, both gates closed. APWR goes to the analogue path
      // unchanged. The live multiplex supplies the full ASK envelope.
      const unsigned first=(one&~0x7ffffu)|2u;
      const unsigned second=(two&0xf0000000u)|(first&0x0fffffffu);
      if(ok){
        rom_set_ana_inf_tx_scale(uint8_t(apwr));
        txProfile.analog=ir(119,0,9);
        txProfile.rf=pbget(7,1);
        ncoPairWrite(first,second);
        rom_set_txclk_en(1);
        txProfile.checked=txProfile.rf==95 && (rd(T1)&0x7ffffu)==(first&0x7ffffu)
          && (rd(T2)&0x7ffffu)==(second&0x7ffffu) && quiet() && (ir(98,1,7)&128u) && !ioBad;
        if(txProfile.checked)timedTx(first,second,false);
        else stream.err=RF_SETUP;
        ncoPairWrite(first,second);wr(T3,third&~GATE);
        rom_set_txclk_en(0);
      }else stream.err=RF_SETUP;
      bool restored=true;
      for(int j=3;j>=0;--j)restored=pbput(ids[j],1,back[j])&&restored;
      for(unsigned j=0;j<4;++j)restored=pbget(ids[j],1)==back[j]&&restored;
      if(ok)iw(119,0,9,saved);
      restored=restored && !ioBad && ir(119,0,9)==saved && !ioBad;
      ncoPairWrite(one&~GATE,two&~GATE);wr(T3,third&~GATE);
      wr(PC,pc&~2u);
      txProfile.restored=restored && quiet();
      if(!txProfile.restored){stream.err=RF_RESTORE;safeBoard=false;}
    }
    wr(RX,rx);wr(MAC,mac);wr(UCLR,0xffff);
    xt_wsr_ps(ps);ESP.wdtEnable(0);ESP.wdtFeed();
  }else stream.err=RF_SETUP;
  wifi_set_opmode_current(NULL_MODE);delay(25);
  if(wifi_get_opmode()!=NULL_MODE || !quiet()){
    stream.err=RF_RESTORE;safeBoard=false;txProfile.restored=false;
  }
}
} // namespace isb
