#pragma once
#include "Receive.h"
#include <cstring>
namespace isb {
static bool selected;
static uint32_t hz;
static int fine;
static char profile[8]="HQ";
static bool rawMode;
static void resume(){
  selected=true;
  if(!receiveStart(hz+fine,profile,rawMode,fine)){
    selected=false;
    Serial.print("ERR ISBRX\n");
  }
}
static bool number(const char *s,uint32_t limit,uint32_t &out){
  if(!s||!*s)return false;
  out=0;
  for(;*s;s++){
    unsigned n=unsigned(*s-'0');
    if(n>9||out>(limit-n)/10)return false;
    out=out*10+n;
  }
  return true;
}
static void summary(){
  rxInfo();
  auto *j=stream.jitter;
  Serial.printf("OK ISB JITTER %u %u %u %u\n",j[0],j[1],j[2],j[3]);
  Serial.printf("OK ISB PLL ctrl1=%u before=%06x after=%06x\n",crystal,sdm0,sdm1);
  Serial.printf("OK ISB HQ2 safe=%u cpu=%u rx=E20 mode=%u cx=%u cy=%u gain=%d monitor=OPEN13 sdk=%s rev=2\n",
    safeBoard,ESP.getCpuFreqMHz(),wifi_get_opmode(),cx,cy,(dsp.gain+8)>>4,system_get_sdk_version());
  Serial.printf("OK ISB STATS frames=%u pairs=%u fault=%u clip=%u late=%u peak=%u gaps=%u\n",
    stream.used,stream.samples,stream.err,dsp.clip,stream.late,stream.worst,stream.gaps);
  Serial.printf("OK ISB PHASE %u %u %u %u radius=%u dds=%u\n",stream.phasePeak[0],stream.phasePeak[1],stream.phasePeak[2],stream.phasePeak[3],stream.radius,dsp.step);
}
static void command(char *s){
  if(!strcmp(s,"STOP")){selected=false;Serial.print("OK STOP\n");return;}
  if(!strcmp(s,"STATUS")){Serial.print("OK STATUS CB_FM_STEREO 4\n");return;}
  if(!strcmp(s,"CAPS")){Serial.print("OK CAPS PCM12\nOK PCM FLOW\nOK RXBLEND 1\n");return;}
  if(!strcmp(s,"CAPABILITIES?")){
    Serial.print("OK CAPABILITIES RX=2.4 TX=2.4\n");return;
  }
  if(!strcmp(s,"DIAG")){
    Serial.printf("OK DIAG RX n=%u drop=%u late=%u fault=%u\n",logRx.cnt,logRx.drop,logRx.late,logRx.fault);
    Serial.printf("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_frames=%u\n",logRx.clips,int(logRx.freq),logRx.locks);
    Serial.printf("OK DIAG LIMIT pairs=%u\n",logRx.limited);
    Serial.printf("OK DIAG AGC row=%u peak=%u changes=%u minlevel=%u maxlevel=%u\n",logRx.gain,logRx.inputPeak,logRx.changes,logRx.minimum,logRx.maximum);
    Serial.printf("OK DIAG TX n=%u under=%u late=%u fault=%u\n",stream.samples,stream.gaps,stream.late,stream.err);
    Serial.printf("OK DIAG TXPOWER apwr=%u requested=%u rf=%u bb=%u gainq20=%d checked=%u restored=%u\n",
      txProfile.apwr,txProfile.requestedRF,txProfile.rf,txProfile.bb,dsp.gain,
      unsigned(txProfile.checked),unsigned(txProfile.restored));
    Serial.printf("OK DIAG TXIQ cx=%u cy=%u span=%d radius=%u clip=%u safe=%u\n",
      cx,cy,dsp.limit,stream.radius,dsp.clip,unsigned(safeBoard));
    Serial.printf("OK DIAG BLEND q8=%d accepted=%u rejected=%u\nOK DIAG END\n",requestedWidth,commandsOk,commandsBad);return;
  }
  if(!strcmp(s,"ISB?")){summary();return;}
  char *p=nullptr,*op=strtok_r(s," \t",&p);
  if(!op)return;
  char *arg=strtok_r(nullptr," \t",&p);
  uint32_t n;
  if(!strcmp(op,"RXPCM")||!strcmp(op,"IQTEST")){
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
    requestedWidth=-1;
    rawMode=!strcmp(op,"IQTEST");hz=n;fine=neg?-int(offset):int(offset);strcpy(profile,kind);
    resume();return;
  }
  // No persistent override. A malformed command, a reset or a new standard
  // PTT can never inherit the experimental RF127 setting.
  const bool benchV19=!strcmp(op,"TXFLOW19");
  if(!strcmp(op,"TXFLOW")||!strcmp(op,"TXPCM")||benchV19){
    if(!selected||!number(arg,191,n)||strtok_r(nullptr," \t",&p)){
      Serial.print("ERR TX\n");return;
    }
    selected=false;
    transmit(hz,n,benchV19);
    // n is the v14 compatibility count (360 virtual 120 kHz ticks/frame).
    // Actual counts are available separately with ISB?.
    if(stream.err && stream.err!=NO_AUDIO)Serial.printf("ERR ISB_%u\n",stream.err);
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

