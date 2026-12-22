// SPDX-License-Identifier: GPL-3.0-or-later
#include <Arduino.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "Dsp.h"
#include "Demod.h"
#include "c5_nco.h"
#include "GdmaIq.h"
#include "WireAM.h"
#include "c5_isb_est.h"
namespace {
constexpr int BAUD=1500000;
// Start in automatic estimator mode. Raw GDMA requires an explicit PATH command.
bool dma=false;
int rxGain=-1,rxLsb=3,rxOrder=1;
isb::RxDSP ds;
struct Summary {unsigned n,fault,worst,late,locks,clip,changes;int freq;};
Summary rx,tx;
void info(const char *fmt,...){
 char line[264];va_list ap;va_start(ap,fmt);
 int count=vsnprintf(line,sizeof(line),fmt,ap);va_end(ap);
 if(count>0)wire::write(line,(unsigned)count<sizeof(line)?(unsigned)count:sizeof(line)-1);
}
static_assert(F_CPU==240000000u,"Select 240 MHz for ESP32-C5.");
constexpr uint32_t iqRate=288000u, slotTicks=F_CPU/iqRate;
constexpr uint32_t slotRemainder=(F_CPU%iqRate)/16000u, slotDivisor=iqRate/16000u;
static_assert(slotTicks*iqRate+slotRemainder*16000u==F_CPU);
static_assert(iqRate==36000u*8);
struct Timing {
  unsigned target,fraction,writes,slotPeak[8],lag32;
  unsigned kCount[4],askMin,askMax;
};
Timing timing;
static HOT void slot(isb::IQ u,unsigned index){
 const uint32_t code=isb::dsp.render(u);
 const unsigned k=code&3u,ask=code>>8;
 const uint32_t gain=((0u-ask)&255u)<<10;
 const uint32_t f=c5nco::cells.fractions[k];
 const uint32_t a=c5nco::cells.first|gain,b=c5nco::cells.second|gain;
 // Keep all word calculations ahead of the deadline, away from APB stores.
 asm volatile(""::"r"(a),"r"(b),"r"(f):"memory");
 unsigned now;
 while(int32_t((now=iqbus::tick())-timing.target)<0){}
 const unsigned lag=now-timing.target;
 if(lag>=slotTicks){if(lag>tx.worst)tx.worst=lag;++tx.late;tx.fault=4;return;}
 c5nco::write(f,a,b);
 if(lag>timing.slotPeak[index])timing.slotPeak[index]=lag;
 if(lag>tx.worst)tx.worst=lag;
 if(lag>=32)++timing.lag32;
 ++timing.writes;++timing.kCount[k];
 if(ask<timing.askMin)timing.askMin=ask;
 if(ask>timing.askMax)timing.askMax=ask;
 // Absolute fractional deadlines stay continuous across rdcycle wrap.
 timing.target+=slotTicks;
 timing.fraction+=slotRemainder;
 if(timing.fraction>=slotDivisor){timing.fraction-=slotDivisor;++timing.target;}
}
static HOT void play(){
 auto& d=isb::dsp;
 constexpr unsigned nominal=4096u;
 timing.target=iqbus::tick()+2*slotTicks;
 // Keep the original 32 ms initial level and 28 ms ramp before PCM.
 if(wire::ingress.flow){
   for(unsigned k=0;k<17280 && !tx.fault;k++){
     unsigned v=k<9216?0:k-9216;
     d.fadeQ12=nominal/6+int((v*(nominal-(nominal/6)))/8064);
     slot({0,0},k&7);
   }
   d.fadeQ12=nominal;
 }
 // Two FIRs generate four samples per PCM pair, then cubic interpolation
 // doubles that rate. Finish each new z only after using its old value.
 // The 38-tap odd branch has a single rounding after all four partial sums.
 while(!tx.fault && !wire::txDone()){
    slot(d.even(d.z[0]),0);
    const uint8_t *p=wire::next();
    unsigned left=wire::Tail-wire::ingress.tail;
    d.fadeQ12=left>=900?nominal:int(nominal*left/900);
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
 c5nco::off();
}
static bool sendAudio(uint64_t hz,unsigned apwr){
 tx={};timing={};timing.askMin=127;
 auto &d=isb::dsp;memset(&d,0,sizeof(d));
 d.monoTx=wire::monoRequest;d.fadeQ12=4096;
 const uint64_t center=d.monoTx?hz:hz+12000u;
 if(!c5nco::prepare(center,apwr)){tx.fault=1;return false;}
 d.polar.reset(c5nco::last.ask);
 if(!c5nco::key()){tx.fault=2;return false;}
 uint32_t ps;asm volatile("csrrci %0,mstatus,8":"=r"(ps)::"memory");
 play();
 asm volatile("csrw mstatus,%0"::"r"(ps):"memory");
 if(!c5nco::release())tx.fault=5;
 return !tx.fault;
}
static bool listen(uint64_t hz,int fine,const char *kind,bool raw){
 rx={};
 memset(&ds,0,sizeof(ds));
 esp_err_t e=dma?iqbus::start(hz,fine,rxGain,rxLsb,rxOrder):est::rx_start(hz,fine,rxGain,rxOrder);
 if(e!=ESP_OK){
   rx.fault=unsigned(e);
   if(dma)iqbus::stop();else est::rx_stop();
   return false;
 }
 isb::rxStep=dma?iqbus::step:est::rx_step();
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
 ++rx.n;
 unsigned level=dma?ds.level:est::pcmrLevel(ds.level,ds.carrier);
 return wire::rxFrame(bound(l),bound(r),level,ds.lock,ds.carrierHz,ds.stereo,ds.marker,ds.swapped);
}
static void capture(){
 if(dma){
   iqbus::run(process);iqbus::stop();
   rx.fault=iqbus::st.fault;rx.late=iqbus::st.late;
   rx.worst=iqbus::st.peak;rx.changes=iqbus::st.active;
 }else{
   est::rx_run(process);est::rx_stop();
   rx.fault=est::rx_stats.fault;rx.late=est::rx_stats.late;
   rx.worst=est::rx_stats.peak;rx.changes=est::rx_stats.active;
 }
}
}
namespace wire {
bool beginRx(uint64_t hz,int fine,const char* profile,bool raw){
 // One new acquisition per tune, with a zero initial AFC rate.
 // The explicit RX fine offset is never carried into the transmitter.
 if(!listen(hz,fine,profile,raw))return false;
 return true;
}
void runRx(){
 capture();
}
bool runTx(uint64_t hz,unsigned apwr){
 return sendAudio(hz,apwr);
}
bool extraCommand(const char *line){
 // Read-only legacy capability. No alternative TX path or gain override.
 if(!strcmp(line,"RFPROFILE?")){text("OK RFPROFILE 1\n");return true;}
 if(!strcmp(line,"DIAG")){
  info("OK DIAG RX n=%u late=%u fault=%u\n",rx.n,rx.late,rx.fault);
  info("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_pairs=%u\n",rx.clip,rx.freq,rx.locks);
  info("OK DIAG LIMIT pairs=%u\n",ds.limited);
  info("OK DIAG RXGAIN index=%d mode=%s\n",dma?rxGain:int(est::rx_stats.gain),dma?"GDMA":"EST");
  if(!dma)info("OK DIAG AGC auto=%u min=%u max=%u peak=%u changes=%u\n",unsigned(rxGain<0),est::rx_stats.gainMin,est::rx_stats.gainMax,est::rx_stats.inputPeak,est::rx_stats.updates);
  info("OK DIAG TX n=%u under=%u late=%u fault=%u\n",tx.n,ingress.gaps,tx.late,tx.fault);
  // TXIQ stays in the protocol for older monitors. ASK saturation and
  // constrained phase choices have separate counters in the NCO report.
  info("OK DIAG TXIQ span=127 peak=%u clip=%u reason=%s mode=NCO2_ASK\n",tx.worst,tx.clip,c5nco::reason);
  const auto &s=c5nco::last;
  info("OK DIAG TXPOWER apwr=%u rf=%u bb=%u digital8=%u band=%u keyed=%u\n",
       s.apwr,s.rf,s.bb,s.ask,s.band,unsigned(s.keyed));
  info("OK DIAG TXSTAGE profile=1 applied=%u mhz=%u native=%u rf=%u bb=%u dc=%u rf_word=%u bb_word=%u checked=%u\n",
       unsigned(s.calibrated),s.mhz,s.native_rf,s.rf,s.bb,
       s.dc_index,s.rf_word,s.bb_word,unsigned(s.checked));
  const auto &p=isb::dsp.polar;
  info("OK DIAG NCO sync=%u fraction=%u ask_pairs=%u ask_stores=%u ask_pdm=0 ask_mode=nearest ask_clamped=%u phase_limited=%u released=%u lo_hz=%llu base_ask=%u\n",
       unsigned(s.checked),timing.writes,timing.writes,2*timing.writes,
       unsigned(p.askClamped),unsigned(p.phaseLimited),unsigned(s.released),(unsigned long long)s.lo,s.ask);
  const unsigned *count=timing.kCount;
  info("OK DIAG CODES k8=%u k9=%u k10=%u k11=%u ask_min=%u ask_max=%u\n",
       count[0],count[1],count[2],count[3],timing.askMin,timing.askMax);
  const unsigned *w=timing.slotPeak;
  info("OK DIAG CLOCK iq_hz=288000 writes=%u peak=%u p0=%u p1=%u p2=%u p3=%u p4=%u p5=%u p6=%u p7=%u lag32=%u\n",
       timing.writes,tx.worst,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7],timing.lag32);
  text("OK DIAG DUAL depth_pct=85 spacing_hz=24000 tag_hz=16 tag_pct=5 tx_hz=36000 rx_hz=40000\nOK DIAG END\n");return true;
 }
 if(!strcmp(line,"AM?") || !strcmp(line,"ISB?")){
  info("OK AMDUAL C5 R1 baud=%d dma=%u gain=%d lsb=%d order=%d fine=%d iq_hz=288000 build=2.2 tx=NCO2_ASK\n",BAUD,dma,rxGain,rxLsb,rxOrder,fineHz);
  info("STAT RX n=%u lock=%u freq=%d peak=%u late=%u fault=%u clip=%u TX n=%u fault=%u late=%u peak=%u clip=%u\n",
    rx.n,rx.locks,rx.freq,rx.worst,rx.late,rx.fault,rx.clip,tx.n,tx.fault,tx.late,tx.worst,tx.clip);
  return true;
 }
 char op[12]={};int f=0,a=0,b=0,h=0;
 int fields=sscanf(line,"%11s %d %d %d %d",op,&f,&a,&b,&h);
 if(fields==5&&!strcmp(op,"PATH")&&(f==0||f==1)&&a>=(f?0:-1)&&a<84&&b>=0&&b<=6&&(h==1||h==-1)){
   dma=f;rxGain=a;rxLsb=b;rxOrder=h;
   info("OK PATH %u %d %d %d\n",dma,rxGain,rxLsb,rxOrder);return true;
 }
 return false;
}
}
void amService(){
 isb::LivePolar::init();
 if(!wire::init(BAUD))return;
 if(c5_radio_init()!=ESP_OK){info("ERR PHY\n");return;}
 c5_radio_idle();
 for(;;)wire::poll();
}

