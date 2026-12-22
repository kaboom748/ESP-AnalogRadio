// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "Receive.h"
#include <cstring>
namespace isb {
static bool selected;
static uint32_t hz;
static int fine;
static char profile[8]="HQ";
static void resume(){
  selected=true;
  if(!receiveStart(hz+fine,profile,false)){
    selected=false;
    Serial.print("ERR AMRX\n");
  }
}
static bool number(const char *s,uint32_t limit,uint32_t &out){
  if(!s||!*s)return false;
  out=0;
  for(;*s;s++){
    unsigned n=unsigned(*s-'0');
    if(n>9||n>limit||out>(limit-n)/10)return false;
    out=out*10+n;
  }
  return true;
}
static void summary(){
  rxInfo();
  auto *j=stream.phasePeak;
  Serial.printf("OK AM JITTER peak_cycles=%u,%u,%u,%u\n",j[0],j[1],j[2],j[3]);
  Serial.printf("OK AM PLL ctrl1=%u before=%06x after=%06x\n",crystal,sdm0,sdm1);
  Serial.printf("OK AM DUAL safe=%u cpu=%u rx=E20 mode=%u monitor=AM1 iq_hz=288000 build=2.2 tx=NCO2_ASK sdk=%s rev=1\n",
    unsigned(safeBoard),ESP.getCpuFreqMHz(),wifi_get_opmode(),system_get_sdk_version());
  Serial.printf("OK AM STATS frames=%u pairs=%u fault=%u clip=%u late=%u peak=%u gaps=%u\n",
    stream.used,stream.samples,stream.err,unsigned(dsp.clip),stream.late,stream.worst,stream.gaps);
  Serial.printf("OK AM PHASE %u %u %u %u cells=%u spacing_hz=%u\n",
    stream.phasePeak[0],stream.phasePeak[1],stream.phasePeak[2],stream.phasePeak[3],
    stream.writes,dsp.monoTx?0u:24000u);
}
static void command(char *s){
  if(!strcmp(s,"STOP")){selected=false;Serial.print("OK STOP\n");return;}
  if(!strcmp(s,"STATUS")){Serial.print("OK STATUS CB_AM_DUAL 1\n");return;}
  if(!strcmp(s,"CAPS")){Serial.print("OK CAPS PCM12\nOK PCM FLOW\nOK CAPS AMDUAL\n");return;}
  if(!strcmp(s,"CAPABILITIES?")){
    Serial.print("OK CAPABILITIES RX=2.4 TX=2.4\n");return;
  }
  if(!strcmp(s,"RFPROFILE?")){Serial.print("OK RFPROFILE 1\n");return;}
  if(!strcmp(s,"CLOCKTEST")){
    selected=false;
    transmit(2442312500u,31,false,true);
    Serial.printf("OK CLOCKTEST error=%u verified=%u restored=%u writes=%u tx_khz=%u idle_khz=%u\n",
      txClock.error,unsigned(txClock.verified),unsigned(txClock.restored),stream.writes,txClock.fast.khz(),txClock.stock.khz());
    return;
  }
  if(!strcmp(s,"DIAG")){
    Serial.printf("OK DIAG RX n=%u drop=%u late=%u fault=%u\n",logRx.cnt,logRx.drop,logRx.late,logRx.fault);
    Serial.printf("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_frames=%u\n",logRx.clips,int(logRx.freq),logRx.locks);
    Serial.printf("OK DIAG LIMIT pairs=%u\n",logRx.limited);
    Serial.printf("OK DIAG AGC row=%u peak=%u changes=%u minlevel=%u maxlevel=%u\n",logRx.gain,logRx.inputPeak,logRx.changes,logRx.minimum,logRx.maximum);
    Serial.printf("OK DIAG TX n=%u under=%u late=%u fault=%u\n",stream.samples,stream.gaps,stream.late,stream.err);
    Serial.printf("OK DIAG TXPOWER apwr=%u rf=%u analog=%u ask_bias=0 checked=%u restored=%u band=24\n",
      txProfile.apwr,txProfile.rf,txProfile.analog,unsigned(txProfile.checked),unsigned(txProfile.restored));
    Serial.printf("OK DIAG TXIQ clip=%u safe=%u tx=NCO2_ASK\n",unsigned(dsp.clip),unsigned(safeBoard));
    Serial.printf("OK DIAG TXSTAGE profile=1 applied=%u checked=%u\n",
      unsigned(txProfile.checked && txProfile.rf==95),unsigned(txProfile.checked));
    Serial.printf("OK DIAG NCO sync=1 ask_pdm=0 ask_mode=nearest sample_stride=4 min_ask=%u max_ask=%u transitions=%u limited=%u cell_hz=1152000\n",
      unsigned(dsp.minAsk),unsigned(dsp.maxAsk),unsigned(dsp.transitions),unsigned(dsp.limited));
    Serial.printf("OK DIAG PLL tx_khz=%u bus_khz=%u idle_khz=%u idlebus_khz=%u verified=%u restored=%u err=%u\n",
      txClock.fast.khz(),txClock.fast.khz(true),txClock.stock.khz(),txClock.stock.khz(true),
      unsigned(txClock.verified),unsigned(txClock.restored),txClock.error);
    auto *w=stream.phasePeak;
    Serial.printf("OK DIAG CLOCK iq_hz=288000 writes=%u peak=%u p0=%u p1=%u p2=%u p3=%u build=2.2 tx=NCO2_ASK\n",
      stream.writes,stream.worst,w[0],w[1],w[2],w[3]);
    Serial.print("OK DIAG DUAL depth_pct=85 spacing_hz=24000 tag_hz=16 tag_pct=5 tx_hz=36000 rx_hz=40000\nOK DIAG END\n");return;
  }
  if(!strcmp(s,"AM?")||!strcmp(s,"ISB?")){summary();return;}
  char *p=nullptr,*op=strtok_r(s," \t",&p);
  if(!op)return;
  char *arg=strtok_r(nullptr," \t",&p);
  uint32_t n;
  if(!strcmp(op,"RXPCM")){
    char *kind=strtok_r(nullptr," \t",&p),*t=strtok_r(nullptr," \t",&p);
    if(!t)t=(char*)"0";
    bool neg=*t=='-';
    unsigned offset;
    if(!number(arg,LO_MAX,n)){Serial.print("ERR FREQUENCY\n");return;}
    if(n>=1 && n<=13)n=(2407u+5u*n)*1000000u+312500u;
    if(n<LO_MIN||!kind||
       (strcmp(kind,"HQ")&&strcmp(kind,"ROBUST")&&strcmp(kind,"MONO"))||
       !number((neg||*t=='+')?t+1:t,50000,offset)||strtok_r(nullptr," \t",&p)){
      Serial.print("ERR TUNE\n");return;
    }
    
    hz=n;fine=neg?-int(offset):int(offset);strcpy(profile,kind);
    resume();return;
  }
  const bool mono=!strcmp(op,"TXMONO");
  if(mono||!strcmp(op,"TXFLOW")||!strcmp(op,"TXPCM")){
    if(!selected||!number(arg,txApwrMax,n)||strtok_r(nullptr," \t",&p)){
      Serial.print("ERR TX\n");return;
    }
    selected=false;
    if(!mono && hz+24000u>LO_MAX){Serial.print("ERR TX\n");return;}
    transmit(hz,n,mono);
    // n is the v14 compatibility count (360 virtual 120 kHz ticks/frame).
    // Actual counts are available separately with AM?.
    if(stream.err && stream.err!=NO_AUDIO)Serial.printf("ERR AM_%u\n",stream.err);
    Serial.printf("OK PDM10_END n=%u u=%u f=%u\n",stream.used*360u,stream.gaps+stream.late,stream.err);
    resume();return;
  }
  Serial.print("ERR COMMAND\n");
}
static void init(){
  system_set_os_print(0);
  wifi_set_opmode_current(NULL_MODE);
  Serial.setRxBufferSize(512);Serial.begin(1500000,SERIAL_8N1);
  Serial.setDebugOutput(false);
  delay(100);
  safeBoard=ESP.getCpuFreqMHz()==160 && crcRom()==0x04d80e19 &&
          matchesSdk(system_get_sdk_version()) && quiet();
}
static void poll(){
  static char line[96];
  static unsigned len;
  static bool bad;
  while(rxFirst>=0 || Serial.available()){
    int c;
    if(rxFirst>=0){c=rxFirst;rxFirst=-1;}
    else c=Serial.read();
    if(c=='\n'){
      if(len&&!bad){line[len]=0;command(line);}
      len=0;bad=false;
    }else if(c!='\r'){
      if((c<32 && c!=9) || c>126 || len>=sizeof(line)-1)bad=true;
      else if(!bad)line[len++]=c;
    }
  }

}
} // namespace isb
