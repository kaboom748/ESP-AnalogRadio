#pragma once
#include "Stream.h"
namespace isb {
constexpr uint32_t LO_MIN=2401000000u, LO_MAX=2482500000u;
constexpr int IF_HZ=20000;
static bool quiet(){
  return !((rd(T1)|rd(T2)|rd(T3))&GATE) && !(rd(PC)&2) && !(rd(PS)&DONE)
    && !(rd(0x3ff20e20)&0x80000000u) && !rd(0x3ff20e28);
}
static unsigned crystal,sdm0,sdm1,qualifiedSDM;
static unsigned sdm(){return ir(99,0,3)*65536u+ir(99,0,4)*256u+ir(99,0,5);}
constexpr int IF_RX_HZ=400000;
static uint32_t rxStep;
static bool tune(uint32_t hz,bool receive=false){
  // V16 solo SDK tuning. Include the 1/1024 MHz tuning residue in the DSP.
  const int64_t wanted=hz; // RX fine is already included for reception only.
  int intermediate=receive?IF_RX_HZ:IF_HZ;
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
  if(receive)rxStep=uint32_t((rem*16384+20000)/40000);
  else dsp.step=uint32_t((rem*16384+72000)/144000);
  if(!(ir(98,1,7)&128) || !quiet() || ioBad)return false;
  qualifiedSDM=sdm1;
  return true;
}
// The normal Web Serial path always uses the original SSB profile. TXFLOW19
// requests one bench comparison. Hardware codes are independent from APWR.
constexpr unsigned BB20=20, SsbRf=63, BenchRf=127;
struct TxProfile {
  unsigned apwr,requestedRF,rf,bb;
  bool checked,restored;
};
static TxProfile txProfile;
static bool emit(unsigned cx,unsigned cy){
  uint32_t saved=rd(PC);
  wr(PC,saved|1);
  unsigned x=pbget(0,2),y=pbget(1,2);
  uint8_t a9=ir(119,0,9),c28=ir(119,0,28),c21=ir(124,1,21);
  unsigned ids[]={2,7,1,6,0},back[5],vals[]={129,txProfile.requestedRF,127,127,BB20};
  for(int j=0;j<5;j++)back[j]=pbget(ids[j],1);
  iw(119,0,9,192);iw(119,0,28,c28|64);iw(124,1,21,c21|1);
  bool good=!ioBad&&ir(119,0,9)==192&&ir(119,0,28)==(c28|64)&&ir(124,1,21)==(c21|1);
  for(int j=0;j<5&&good;j++)good=pbput(ids[j],1,vals[j])&&pbget(ids[j],1)==vals[j];
  good=good&&pbput(0,2,cx)&&pbput(1,2,cy)&&pbget(0,2)==cx&&pbget(1,2)==cy;
  // Check the final state after applying both centres, not just the last
  // echo of each separate write. Never play a mismatched gain profile.
  txProfile.rf=pbget(7,1);
  txProfile.bb=pbget(0,1);
  txProfile.checked=good && !ioBad && txProfile.rf==txProfile.requestedRF &&
    txProfile.bb==BB20 && pbget(2,1)==129 && pbget(1,1)==127 &&
    pbget(6,1)==127 && chip6_sleep_params[10]==cx && chip6_sleep_params[11]==cy &&
    quiet();
  if(txProfile.checked)stream.run(cx,cy);
  else stream.err=RF_SETUP;
  bool restored=pbput(0,2,x);
  restored=pbput(1,2,y)&&restored;
  for(int j=4;j>=0;j--)restored=pbput(ids[j],1,back[j])&&restored;
  iw(119,0,9,a9);iw(119,0,28,c28);iw(124,1,21,c21);
  for(int j=0;j<5;j++)restored=restored&&pbget(ids[j],1)==back[j];
  restored=restored&&pbget(0,2)==x&&pbget(1,2)==y&&ir(119,0,9)==a9&&ir(119,0,28)==c28&&ir(124,1,21)==c21&&!ioBad;
  wr(PC,saved&~2u);
  txProfile.restored=restored&&quiet();
  return txProfile.restored;
}

static bool safeBoard;
static unsigned cx,cy;
static void transmit(uint32_t hz,unsigned apwr,bool benchV19){
  memset(&stream,0,sizeof stream);
  memset(&dsp,0,sizeof dsp);
  txProfile={apwr,benchV19?BenchRf:SsbRf,0,0,false,false};
  ioBad=0;
  Serial.flush();
  bool good=safeBoard && hz>=LO_MIN && hz<=LO_MAX && apwr<=txApwrMax && tune(hz);
  // The two BB20 centres are specific to this chip and this calibration.
  cx=chip6_sleep_params[10];cy=chip6_sleep_params[11];
  if(good && cx>=16 && cx<=111 && cy>=16 && cy<=111){
    int headroom=40;
    for(int d : {int(cx),int(cy),127-int(cx),127-int(cy)})if(d<headroom)headroom=d;
    dsp.limit=headroom;
    // Scale relative to both measured DAC centres before noise shaping.
    dsp.gain=apwrGain(apwr,408,headroom,40);
    ESP.wdtFeed(); ESP.wdtDisable();
    uint32_t ps=xt_rsil(15);
    unsigned mac=rd(MAC),rx=rd(RX);
    wr(MAC,0);wr(RX,rx|(1u<<27)); wr(UCLR,0xffff);
    if(stream.prime()){
      if(!quiet())stream.err=RF_SETUP;
      else if(!emit(cx,cy)){stream.err=RF_RESTORE;safeBoard=false;}
    }
    wr(RX,rx);wr(MAC,mac);
    wr(UCLR,0xffff);
    xt_wsr_ps(ps);ESP.wdtEnable(0);ESP.wdtFeed();
  }else stream.err=RF_SETUP;
  wifi_set_opmode_current(NULL_MODE);
  delay(25);
  if(wifi_get_opmode()!=NULL_MODE || !quiet()){
    stream.err=RF_RESTORE;safeBoard=false;
  }
}
} // namespace isb

