// SPDX-License-Identifier: GPL-3.0-or-later
#include <Arduino.h>
#include <stdio.h>
#include <stdarg.h>
#include "Dsp.h"
#include "Demod.h"
#include "c5_iq_tx.h"
#include "GdmaIq.h"
#include "WireISB.h"
#include "c5_isb_est.h"
namespace {
constexpr int BAUD=1500000;
// Start in automatic estimator mode. Raw GDMA requires an explicit PATH command.
bool dma=false;
int rxGain=-1,rxLsb=3,rxOrder=1,txOrder=1;
isb::RxDSP ds;
struct Summary {unsigned n,fault,worst,late,locks,clip,changes;int freq;};
Summary rx,tx;
void info(const char *fmt,...){
 char line[264];va_list ap;va_start(ap,fmt);
 int count=vsnprintf(line,sizeof(line),fmt,ap);va_end(ap);
 if(count>0)wire::write(line,(unsigned)count<sizeof(line)?(unsigned)count:sizeof(line)-1);
}
uint32_t target,fraction;
static FAST void slot(isb::IQ u){
 auto code=isb::dsp.render(u);
 unsigned now;
 while(int32_t((now=iqbus::tick())-target)<0){}
 c5_iq_tx_write(code.i,code.q*txOrder);
 unsigned lag=now-target;if(lag>tx.worst)tx.worst=lag;
 if(lag>=1666)tx.late++;
 if(lag>6666)tx.fault=4;
 target+=1666;fraction+=2;
 if(fraction>=3){fraction-=3;target++;}
}
static HOT void play(){
 auto& d=isb::dsp;
 target=iqbus::tick()+1900;fraction=0;
 // Give the receiver carrier and pilot during the 60 ms soft start.
 const int nominal=d.gain;
 if(wire::ingress.flow){
   for(unsigned k=0;k<8640 && !tx.fault;k++){
     unsigned v=k<4608?0:k-4608;
     d.gain=nominal/6+int((v*(nominal-(nominal/6)))/4032);
     slot({0,0});
   }
   d.gain=nominal;
 }
 while(!tx.fault){
    slot(d.z[0]);
    if(wire::txDone())break;
    const uint8_t *p=wire::next();
    {
       unsigned left=wire::Tail-wire::ingress.tail;
       d.gain=left>=900?nominal:int(nominal*left/900);
    }
    d.load(p);
    slot(d.z[1]);
    slot(d.z[2]); d.stage1();
    slot(d.z[3]); d.stage2();
    tx.n++;
    // Streaming stops after a 150 ms input gap or a framing/clock fault.
 }
 c5_iq_tx_write(0,0);
}
static bool sendAudio(uint64_t hz,unsigned apwr){
 tx={};
 if(!c5_iq_tx_prepare(hz,apwr)){tx.fault=1;return false;}
 auto &d=isb::dsp;memset(&d,0,sizeof(d));
 d.limit=511;d.gain=isb::apwrGain(apwr,2660,1,1);
 d.step=uint32_t(((uint64_t(hz)-c5_iq_tx_lo_hz())*4294967296ULL+72000)/144000);
 if(!c5_iq_tx_key()){tx.fault=2;c5_iq_tx_release();return false;}
 uint32_t ps;asm volatile("csrrci %0,mstatus,8":"=r"(ps)::"memory");
 play();
 asm volatile("csrw mstatus,%0"::"r"(ps):"memory");
 c5_iq_tx_release();
 tx.clip=d.clip;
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
 ds.init(!strcmp(kind,"MONO"),raw,!strcmp(kind,"ROBUST"));
 return true;
}
static inline int bound(int v){return v< -2048? -2048:v>2047?2047:v;}
static bool IRAM_ATTR process(int i,int q){
 int l,r;ds.process(i,q,l,r);
 if(ds.lock)++rx.locks;
 if(ds.carrier)rx.freq=ds.pilotHz;
 if(!ds.raw && (l>2047||l< -2048||r>2047||r< -2048))rx.clip++;
 ++rx.n;
 unsigned level=dma?ds.level:est::pcmrLevel(ds.level,ds.carrier);
 return wire::rxFrame(bound(l),bound(r),level,ds.lock&&!ds.mono,ds.carrier,ds.pilotHz,ds.blend);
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
 ds.blend.init(requestedWidth);
 return true;
}
void runRx(){
 capture();
 requestedWidth=ds.blend.request;
 changes=ds.blend.accepted;invalidWidths=ds.blend.rejected;
}
bool runTx(uint64_t hz,unsigned apwr){
 return sendAudio(hz,apwr);
}
bool extraCommand(const char *line){
 if(!strcmp(line,"DIAG")){
  info("OK DIAG RX n=%u late=%u fault=%u\n",rx.n,rx.late,rx.fault);
  info("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_pairs=%u\n",rx.clip,rx.freq,rx.locks);
  info("OK DIAG LIMIT pairs=%u\n",ds.limited);
  info("OK DIAG RXGAIN index=%d mode=%s\n",dma?rxGain:int(est::rx_stats.gain),dma?"GDMA":"EST");
  if(!dma)info("OK DIAG AGC auto=%u min=%u max=%u peak=%u changes=%u\n",unsigned(rxGain<0),est::rx_stats.gainMin,est::rx_stats.gainMax,est::rx_stats.inputPeak,est::rx_stats.updates);
  info("OK DIAG TX n=%u under=%u late=%u fault=%u\n",tx.n,ingress.gaps,tx.late,tx.fault);
  info("OK DIAG BLEND q8=%d accepted=%u rejected=%u\nOK DIAG END\n",requestedWidth,changes,invalidWidths);return true;
 }
 if(!strcmp(line,"AM?") || !strcmp(line,"ISB?")){
  info("OK CQUAM C5 R1 baud=%d dma=%u gain=%d lsb=%d order=%d txorder=%d fine=%d trim=%d\n",BAUD,dma,rxGain,rxLsb,rxOrder,txOrder,fineHz,0);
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
 if(!wire::init(BAUD))return;
 if(c5_radio_init()!=ESP_OK){info("ERR PHY\n");return;}
 c5_radio_idle();
 for(;;)wire::poll();
}

