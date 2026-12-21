// SPDX-License-Identifier: GPL-3.0-or-later
// Half-duplex CB SSB Stereo. The DSP and the on-air format match C5 ISB R11.
#include <Arduino.h>
#include <stdio.h>
#include <stdarg.h>
#include "Platform.h"
#include <math.h>
#include <string.h>
// Give the inline class members internal linkage. The Xtensa toolchain
// otherwise moves the literals of COMDAT functions out of IRAM.
namespace {
#include "Dsp.h"
#include "Demod.h"
#include "LocalRadioText.h"
}
#include "IqTx.h"
#include "WireISB.h"
#include "Estimator.h"

namespace {
constexpr unsigned channel=2442312500u;
int rxGain=-1,rxOrder=1,txOrder=1;
isb::RxDSP ds;
uint8_t testpcm[36][3];
struct Summary {
  unsigned n,fault,worst,late,locks,clip,changes;
  int freq;
  unsigned span,overruns;
};
Summary rx,tx;
unsigned goal,beginSample,len;
void info(const char *fmt,...){
 char line[264];va_list ap;va_start(ap,fmt);
 int count=vsnprintf(line,sizeof(line),fmt,ap);va_end(ap);
 if(count>0)wire::write(line,(unsigned)count<sizeof(line)?(unsigned)count:sizeof(line)-1);
}
#include "TxCorrection.h"
static void mkTest(){
 for(int j=0;j<36;j++){
   unsigned l=int(lroundf(700.f*sinf(2.f*PI*j/36)))&4095u;
   unsigned r=int(lroundf(700.f*sinf(6.f*PI*j/36)))&4095u;
   auto *v=testpcm[j];v[0]=l;v[1]=(l>>8)|(r<<4);v[2]=r>>4;
 }
}
uint32_t target,fraction;
static FAST void slot(isb::IQ u){
 const auto code=isb::dsp.render(u);
 unsigned now;
 while(int32_t((now=hw::tick())-target)<0){}
 const unsigned lag=now-target;
 if(lag>tx.worst)tx.worst=lag;
 if(lag>=32)++tx.overruns;
 if(lag>=hw::slotTicks)++tx.late;
 if(lag>4*hw::slotTicks){tx.fault=4;return;}
 iq_tx_write(code.i,code.q*txOrder);
 // Bresenham on absolute deadlines. No phase reset at CCOUNT wrap.
 target+=hw::slotTicks;
 fraction+=hw::slotRemainder;
 if(fraction>=hw::slotDivisor){fraction-=hw::slotDivisor;++target;}
}
static HOT void play(bool test){
 auto& d=isb::dsp;
 unsigned pos=0;
 target=hw::tick()+hw::slotTicks*2;fraction=0;
 const int nominal=d.gain;
 // TXFLOW has already consumed the first credit window. Send the two
 // references alone for 60 ms before introducing the audio.
 if(!test && wire::ingress.flow){
   for(unsigned k=0;k<8640 && !tx.fault;k++){
     unsigned v=k<4608?0:k-4608;
     d.gain=nominal/6+int((v*(nominal-(nominal/6)))/4032);
     slot({0,0});
     if(!iq_tx_ok())tx.fault=5;
   }
   d.gain=nominal;
 }
 while(!tx.fault){
    slot(d.z[0]);
    if(test?tx.n>=36000u:wire::txDone())break;
    const uint8_t *p=test?testpcm[pos]:wire::next();
    if(!test){
       unsigned left=wire::Tail-wire::ingress.tail;
       d.gain=left>=900?nominal:int(nominal*left/900);
    }
    d.load(p); d.hilbertPart<0,30>();
    slot(d.z[1]); d.hilbertPart<30,52>();
    slot(d.z[2]); d.hilbertPart<82,46>(); d.stage1();
    slot(d.z[3]); d.stage2();
    if(!iq_tx_ok())tx.fault=5;
    if(++pos==36)pos=0;
    ++tx.n;
 }
 if(iq_tx_ok())iq_tx_write(0,0);
 if(!iq_tx_ok())tx.fault=5;
}
static bool sendAudio(uint64_t hz,unsigned apwr,bool test){
 tx={};
 if(test)mkTest();
 if(!power::prepare(24,apwr)||hz<hw::minHz||hz>hw::maxHz){tx.fault=1;return false;}
 if(!iq_tx_prepare(hz,apwr)){tx.fault=1;iq_tx_release();return false;}
 power::last.rf=iq_tx_rf();
 power::last.bb=iq_tx_last_stage()->bb;
 const uint64_t lo=iq_tx_lo_hz();
 tx.span=iq_tx_limit();
 if(lo>hz || hz-lo<19500 || hz-lo>20500 || tx.span!=511){
   tx.fault=3;iq_tx_release();return false;
 }
 auto &d=isb::dsp;
 memset(&d,0,sizeof(d));
 d.limit=tx.span;
 d.gain=power::last.gain;
 d.safePeak=int((unsigned(d.limit-2)*isb::txUnit)/unsigned(d.gain));
 d.step=hw::phaseStep(hz,lo);
 if(!iq_tx_key()){tx.fault=2;iq_tx_release();return false;}
 power::last.keyed=true;
 uint32_t saved=hw::enter();
 play(test);
 hw::leave(saved);
 iq_tx_release();
 tx.clip=d.clip;
 return !tx.fault;
}

static bool listen(uint64_t hz,int fine,const char *kind,bool raw){
 rx={};
 memset(&ds,0,sizeof(ds));
 esp_err_t e=est::rx_start(hz,fine,rxGain,rxOrder);
 if(e!=ESP_OK){rx.fault=unsigned(e);est::rx_stop();return false;}
 isb::rxStep=est::rx_step();
 ds.init(!strcmp(kind,"MONO"),raw,!strcmp(kind,"ROBUST"));
 return true;
}
static inline int bound(int v){return v< -2048? -2048:v>2047?2047:v;}
static bool IRAM_ATTR process(int i,int q){
 int l,r;ds.process(i,q,l,r);
 if(ds.lock){rx.locks++;rx.freq=ds.pilotHz;}
 if(!ds.raw && (l>2047||l< -2048||r>2047||r< -2048))rx.clip++;
 const unsigned n=rx.n++;
 const unsigned level=est::pcmrLevel(ds.level,ds.lock);
 if(!goal){
   return wire::rxFrame(bound(l),bound(r),level,ds.lock&&!ds.mono,ds.pilotHz,ds.blend);
 }
 if(n>=beginSample && n-beginSample<len){
   auto *pair=wire::buffer.samples[n-beginSample];
   pair[0]=ds.raw?l:bound(l);
   pair[1]=ds.raw?r:bound(r);
 }
 return rx.n<goal;
}
static void capture(){
 est::rx_run(process);est::rx_stop();
 rx.fault=est::rx_stats.fault;rx.late=est::rx_stats.late;
 rx.worst=est::rx_stats.peak;rx.changes=est::rx_stats.active;
}
}
namespace wire {
bool beginRx(uint64_t hz,int fine,const char* profile,bool raw){
 goal=0;
 if(!listen(hz,fine,profile,raw))return false;
 ds.blend.init(requestedWidth);
 return true;
}
void runRx(){
 capture();
 requestedWidth=ds.blend.request;
 changes=ds.blend.accepted;invalidWidths=ds.blend.rejected;
}
bool runTx(uint64_t hz,unsigned apwr){return sendAudio(hz,apwr,false);}
bool extraCommand(const char *line){
 if(!strcmp(line,"RFPROFILE?") || !strcmp(line,"RFPROFILE 0") || !strcmp(line,"RFPROFILE 1")){
  if(line[9]==' ' && !iq_tx_set_profile(line[10]=='1'))text("ERR BUSY\n");
  else info("OK RFPROFILE %u\n",unsigned(iq_tx_profile()));
  return true;
 }
 if(!strcmp(line,"RFTABLE?")){
  for(unsigned ch=1;ch<=13;++ch){
   C6TxStage row{};
   const bool ok=iq_tx_preview(ch,&row);
   info("OK RFTABLE ch=%u native=%u rf=%u bb=%u dc=%u wifi_trim=%d valid=%u\n",
        ch,row.native_rf,row.rf,row.bb,row.dc_index,row.wifi_trim,unsigned(ok));
  }
  text("OK RFTABLE END\n");return true;
 }
 if(power::command(line))return true;
 if(!strcmp(line,"DIAG")){
  const auto &ag=est::rx_stats;
  info("OK DIAG RX n=%u late=%u fault=%u\n",rx.n,rx.late,rx.fault);
  info("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_pairs=%u\n",rx.clip,rx.freq,rx.locks);
  info("OK DIAG LIMIT pairs=%u\n",ds.limited);
  info("OK DIAG RXGAIN index=%u mode=EST\n",ag.gain);
  info("OK DIAG IQ window=%u retries=%u stale=%u cycles=%u\n",ag.window,ag.retries,ag.stale,ag.cycles);
  info("OK DIAG AGC auto=%u min=%u max=%u peak=%u changes=%u\n",unsigned(rxGain<0),ag.gainMin,ag.gainMax,ag.inputPeak,ag.updates);
  info("OK DIAG TX n=%u under=%u late=%u fault=%u\n",tx.n,ingress.gaps,tx.late,tx.fault);
  info("OK DIAG TXIQ span=%u lag32=%u peak=%u clip=%u reason=%s\n",tx.span,tx.overruns,tx.worst,tx.clip,iq_tx_error());
  power::diagnostics();
  const auto &s=*iq_tx_last_stage();
  info("OK DIAG TXSTAGE profile=%u applied=%u ch=%u native=%u rf=%u bb=%u dc=%u rf_word=%u bb_word=%u checked=%u\n",
       unsigned(iq_tx_profile()),unsigned(s.calibrated),s.channel,s.native_rf,s.rf,s.bb,
       s.dc_index,s.rf_word,s.bb_word,unsigned(s.checked));
  info("OK DIAG DRIVE limited=%u peak_code=%u\n",isb::dsp.limitedPairs,isb::dsp.peakCode);
  info("OK DIAG BLEND q8=%d accepted=%u rejected=%u\nOK DIAG END\n",requestedWidth,changes,invalidWidths);return true;
 }
 if(!strcmp(line,"ISB?")){
  info("OK ISB %s R2 baud=%u dma=0 gain=%d order=%d txorder=%d fine=%d trim=0 build=2.1\n",hw::name,hw::baud,rxGain,rxOrder,txOrder,fineHz);
  info("STAT RX n=%u lock=%u freq=%d peak=%u late=%u fault=%u clip=%u TX n=%u fault=%u late=%u peak=%u clip=%u\n",
    rx.n,rx.locks,rx.freq,rx.worst,rx.late,rx.fault,rx.clip,tx.n,tx.fault,tx.late,tx.worst,tx.clip);
  return true;
 }
 char op[12]={},extra=0;int f=0,a=0,b=0,h=0;
 int fields=sscanf(line,"%11s %d %d %d %d %c",op,&f,&a,&b,&h,&extra);
 if(fields==5&&!strcmp(op,"PATH")&&f==0&&a>=-1&&a<=int(est::maxGainIndex)&&b>=0&&b<=6&&(h==1||h==-1)){
   rxGain=a;rxOrder=h;
   info("OK PATH 0 %d %d %d\n",rxGain,b,rxOrder);return true;
 }
#if CONFIG_IDF_TARGET_ESP32
 if(fields==2&&!strcmp(op,"BANK")&&(f==1||f==2)){
   if(iq_tx_set_bank(unsigned(f)))info("OK BANK %u\n",iq_tx_bank());else text("ERR BANK\n");
   return true;
 }
#endif
 // Bench only. Bound TX to one second and reject any trailing input.
 int used=0;
 if(fields==4&&!strcmp(op,"TONE") && sscanf(line,"TONE %6d %3d %2d %n",&f,&a,&b,&used)==3 &&
     used>0 && !line[used] && f>=-50000&&f<=50000&&a>=0&&a<=191&&(b==1||b==-1)){
   int keep=txOrder;txOrder=b;
   info("START TX\n");flush();
   sendAudio(channel+f,a,true);
   info("TX n=%u fault=%u clip=%u peak=%u late=%u reason=%s span=%u lag32=%u\n",tx.n,tx.fault,tx.clip,tx.worst,tx.late,iq_tx_error(),tx.span,tx.overruns);
   txOrder=keep;return true;
 }
 const bool raw=!strcmp(op,"SAMP");
 if(fields==2&&(raw||!strcmp(op,"DEMOD"))&&f>=-50000&&f<=50000){
   goal=raw?32000:64000;len=raw?4096:4000;
   beginSample=goal/2-len/2;
   if(!listen(channel,f,"HQ",raw)){info("ERR START %u\n",rx.fault);goal=0;return true;}
   info("START RX\n");flush();capture();
   unsigned pairs=rx.n==goal?len:0;
   info("RX n=%u lock=%u freq=%d late=%u peak=%u clips=%u fault=%u active=%u elapsed=%u pairs=%u\n",
        rx.n,rx.locks,rx.freq,rx.late,rx.worst,rx.clip,rx.fault,rx.changes,est::rx_stats.cycles,pairs);
   if(pairs)write(buffer.samples,pairs*4);
   goal=0;return true;
 }
 return false;
}
}
void isbService(){
 if(!wire::init(hw::baud))return;
 if(hw::init()!=ESP_OK){info("ERR PHY\n");return;}
 hw::idle();
 for(;;)wire::poll();
}
