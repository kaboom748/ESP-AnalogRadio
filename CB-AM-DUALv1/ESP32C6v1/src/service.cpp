// SPDX-License-Identifier: GPL-3.0-or-later
// Half-duplex dual AM, PCM12 protocol 1.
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
}
#include "NcoRadio.h"
#include "WireAM.h"
#include "Estimator.h"

namespace {
int rxGain=-1,rxOrder=1;
isb::RxDSP ds;
struct Summary {
  unsigned n,fault,worst,late,locks,clip,changes;
  int freq;
};
Summary rx,tx;
unsigned goal,beginSample,len;
void info(const char *fmt,...){
 char line[264];va_list ap;va_start(ap,fmt);
 int count=vsnprintf(line,sizeof(line),fmt,ap);va_end(ap);
 if(count>0)wire::write(line,(unsigned)count<sizeof(line)?(unsigned)count:sizeof(line)-1);
}
struct Timing {
 unsigned target,fraction,writes,slotPeak[8],lag32,code[4],askMin,askMax;
};
Timing timing;

static HOT void slot(isb::IQ audio,unsigned n){
 // Read the next sample and both ASK register values before the deadline.
 auto &t=timing;
 const unsigned packed=isb::dsp.render(audio);
 const unsigned idx=packed&3u, ask=packed>>8;
 const uint32_t f=nco::words.fraction[idx];
 const auto gain=nco::words.ask[ask];
 asm volatile(""::"r"(f),"r"(gain.first),"r"(gain.second):"memory");
 unsigned now;
 while(int32_t((now=hw::tick())-t.target)<0){}
 nco::write(f,gain);
 const unsigned lag=now-t.target;
 if(lag>t.slotPeak[n])t.slotPeak[n]=lag;
 if(lag>tx.worst)tx.worst=lag;
 if(lag>=32)++t.lag32;
 if(lag>=hw::slotTicks)++tx.late;
 if(lag>4*hw::slotTicks)tx.fault=4;
 ++t.writes;
 ++t.code[idx];
 if(ask<t.askMin)t.askMin=ask;
 if(ask>t.askMax)t.askMax=ask;
 // Fractional deadlines use 555 and 556 cycles at 160 MHz, also at wrap.
 t.target+=hw::slotTicks;
 t.fraction+=hw::slotRemainder;
 if(t.fraction>=hw::slotDivisor){t.fraction-=hw::slotDivisor;++t.target;}
}

static HOT void play(){
 auto& d=isb::dsp;
 timing.target=hw::tick()+2*hw::slotTicks;
 if(wire::ingress.flow){
   // Preserve the 32 ms initial level and 28 ms ramp before the first PCM.
   for(unsigned k=0;k<17280 && !tx.fault;k++){
     const unsigned v=k<9216?0:k-9216;
     d.fadeQ12=683+int((v*3413u)/8064u);
     slot({0,0},k&7);
   }
 }
 d.fadeQ12=4096;
 while(!tx.fault && !wire::txDone()){
    slot(d.even(d.z[0]),0);
    const uint8_t *p=wire::next();
    const unsigned left=wire::Tail-wire::ingress.tail;
    d.fadeQ12=left>=900?4096:int((left*4096u)/900u);
    slot(d.midpoint(),1);
    d.load(p);d.start();d.taps<0,3>();
    slot(d.even(d.z[1]),2);
    wire::receiveBytes();
    slot(d.midpoint(),3);
    d.z[1]=isb::odd<5>(d.b,isb::hb2);d.taps<3,6>();
    slot(d.even(d.z[2]),4);
    d.taps<6,13>();
    slot(d.midpoint(),5);
    wire::receiveBytes();
    slot(d.even(d.z[3]),6);
    d.taps<13,19>();d.finish();
    slot(d.midpoint(),7);
    d.z[2]=d.b[5];d.z[3]=isb::odd<5>(d.b,isb::hb2);
    ++tx.n;
 }
 nco::mute();
}
static bool sendAudio(uint64_t hz,unsigned apwr){
 tx={};
 timing={};
 timing.askMin=127;
 if(hz<hw::minHz || hz>hw::maxHz || (!wire::monoRequest && hz+24000u>hw::maxHz)){
   tx.fault=1;
   return false;
 }
 const uint32_t center=uint32_t(hz)+(wire::monoRequest?0u:12000u);
 if(!nco::prepare(center,apwr)){tx.fault=1;return false;}
 auto &d=isb::dsp;
 memset(&d,0,sizeof(d));
 d.monoTx=wire::monoRequest;
 d.polar.reset(nco::stage.baseAsk);
 if(!nco::key()){tx.fault=2;return false;}
 const uint32_t saved=hw::enter();
 play();
 hw::leave(saved);
 if(!nco::release())tx.fault=5;
 return !tx.fault;
}

static bool listen(uint64_t hz,int fine,const char *kind,bool raw){
 rx={};
 memset(&ds,0,sizeof(ds));
 esp_err_t e=est::rx_start(hz,fine,rxGain,rxOrder);
 if(e!=ESP_OK){rx.fault=unsigned(e);est::rx_stop();return false;}
 isb::rxStep=est::rx_step();
 ds.init(raw,!strcmp(kind,"ROBUST"));
 ds.forceMono=!strcmp(kind,"MONO");
 return true;
}
static inline int bound(int v){return v< -2048? -2048:v>2047?2047:v;}
static bool IRAM_ATTR process(int i,int q){
 int l,r;ds.process(i,q,l,r);
 if(!ds.output(l,r))return true;
 if(ds.lock)++rx.locks;
 if(ds.carrier)rx.freq=ds.carrierHz;
 if(!ds.raw && (l>2047||l< -2048||r>2047||r< -2048))rx.clip++;
 const unsigned n=rx.n++;
 const unsigned level=est::pcmrLevel(ds.level,ds.carrier);
 if(!goal){
   return wire::rxFrame(bound(l),bound(r),level,ds.lock,ds.carrierHz,ds.stereo,ds.marker,ds.swapped);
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
 return true;
}
void runRx(){
 capture();
}
bool runTx(uint64_t hz,unsigned apwr){return sendAudio(hz,apwr);}
bool extraCommand(const char *line){
 if(!strcmp(line,"RFPROFILE?")){text("OK RFPROFILE 1\n");return true;}
 if(!strcmp(line,"DIAG")){
  const auto &ag=est::rx_stats;
  info("OK DIAG RX n=%u late=%u fault=%u\n",rx.n,rx.late,rx.fault);
  info("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_pairs=%u\n",rx.clip,rx.freq,rx.locks);
  info("OK DIAG LIMIT pairs=%u\n",ds.limited);
  info("OK DIAG RXGAIN index=%u mode=EST\n",ag.gain);
  info("OK DIAG IQ window=%u retries=%u stale=%u cycles=%u\n",ag.window,ag.retries,ag.stale,ag.cycles);
  info("OK DIAG AGC auto=%u min=%u max=%u peak=%u changes=%u\n",unsigned(rxGain<0),ag.gainMin,ag.gainMax,ag.inputPeak,ag.updates);
  info("OK DIAG TX n=%u under=%u late=%u fault=%u\n",tx.n,ingress.gaps,tx.late,tx.fault);
  const auto &s=nco::stage;
  const auto &p=isb::dsp.polar;
  // TXIQ stays in the wire protocol. No DAC codes are driven by this TX.
  info("OK DIAG TXIQ span=0 lag32=%u peak=%u clip=0 reason=%s\n",timing.lag32,tx.worst,s.reason?s.reason:"TX_IDLE");
  info("OK DIAG TXPOWER apwr=%u rf=%u bb=%u base_ask=%u band=24 keyed=%u\n",
       s.apwr,s.rf,s.bb,s.baseAsk,unsigned(s.started));
  info("OK DIAG TXSTAGE profile=1 applied=%u ch=%u native=%u rf=%u bb=%u dc=%u rf_word=%u bb_word=%u checked=%u\n",
       unsigned(s.calibrated),s.channel,s.nativeRf,s.rf,s.bb,s.dcIndex,s.rfWord,s.bbWord,unsigned(s.checked));
  const unsigned *w=timing.slotPeak;
  info("OK DIAG CLOCK iq_hz=288000 writes=%u peak=%u p0=%u p1=%u p2=%u p3=%u p4=%u p5=%u p6=%u p7=%u lag32=%u\n",
       timing.writes,tx.worst,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7],timing.lag32);
  info("OK DIAG NCO sync=%u fraction=%u ask_pairs=%u ask_stores=%u ask_pdm=0 ask_mode=nearest ask_clamped=%u phase_limited=%u released=%u lo_hz=%u base_ask=%u\n",
       unsigned(s.checked),timing.writes,timing.writes,2u*timing.writes,p.askClamped,p.phaseLimited,unsigned(s.released),s.loHz,s.baseAsk);
  info("OK DIAG CODES k8=%u k9=%u k10=%u k11=%u ask_min=%u ask_max=%u\n",
       timing.code[0],timing.code[1],timing.code[2],timing.code[3],timing.askMin,timing.askMax);

  text("OK DIAG DUAL depth_pct=85 spacing_hz=24000 tag_hz=16 tag_pct=5 tx_hz=36000 rx_hz=40000\nOK DIAG END\n");return true;
 }
 if(!strcmp(line,"AM?") || !strcmp(line,"ISB?")){
  info("OK AMDUAL %s R1 baud=%u dma=0 gain=%d order=%d fine=%d trim=0 build=2.2 tx=NCO2_ASK iq_hz=288000\n",hw::name,hw::baud,rxGain,rxOrder,fineHz);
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
 return false;
}
}
void amService(){
 isb::LivePolar::init();
 if(!wire::init(hw::baud))return;
 if(hw::init()!=ESP_OK){info("ERR PHY\n");return;}
 hw::idle();
 for(;;)wire::poll();
}
