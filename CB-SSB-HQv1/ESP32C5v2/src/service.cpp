// SPDX-License-Identifier: GPL-3.0-or-later
#include <Arduino.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "Dsp.h"
#include "Demod.h"
#include "c5_iq_tx.h"
#include "GdmaIq.h"
#include "WireISB.h"
#include "c5_isb_est.h"
namespace {
constexpr unsigned channel=2442312500u;
constexpr int BAUD=1500000;
// Start in automatic estimator mode. Raw GDMA requires an explicit PATH command.
bool dma=false;
int rxGain=-1,rxLsb=3,rxOrder=1,txOrder=1;
isb::RxDSP ds;
uint8_t testpcm[36][3];
struct Summary {unsigned n,fault,worst,late,locks,clip,changes;int freq;};
Summary rx,tx;
alignas(4) int16_t samples[4096][2];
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
static HOT void play(bool test){
 auto& d=isb::dsp;
 unsigned pos=0;
 target=iqbus::tick()+1900;fraction=0;
 // Let the remote receiver acquire a low, steady pilot, then increase both
 // references together. V14's initial credit has already been consumed.
 const int nominal=d.gain;
 if(!test && wire::ingress.flow){
   for(unsigned k=0;k<8640 && !tx.fault;k++){
     unsigned v=k<4608?0:k-4608;
     d.gain=nominal/6+int((v*(nominal-(nominal/6)))/4032);
     slot({0,0});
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
    d.load(p); d.hilbertPart<0,32>();
    slot(d.z[1]); d.hilbertPart<32,50>();
    slot(d.z[2]); d.hilbertPart<82,46>(); d.stage1();
    slot(d.z[3]); d.stage2();
    if(++pos==36)pos=0;
    tx.n++;
    // Streaming stops after a 150 ms input gap or a framing/clock fault.
 }
 c5_iq_tx_write(0,0);
}
static bool sendAudio(uint64_t hz,unsigned apwr,bool test){
 tx={};if(test)mkTest();
 if(!power::prepare(c5_frequency_is_5g(hz)?5:24,apwr)){tx.fault=3;return false;}
 if(!c5_iq_tx_prepare(hz,apwr)){tx.fault=1;c5_iq_tx_release();return false;}
 power::last.rf=c5_iq_tx_rf();
 power::last.bb=c5_iq_tx_last_stage()->bb;
 auto &d=isb::dsp;memset(&d,0,sizeof(d));
 d.limit=511;d.gain=power::last.gain;
 d.safePeak=int((unsigned(d.limit-2)*isb::txUnit)/unsigned(d.gain));
 d.step=uint32_t(((uint64_t(hz)-c5_iq_tx_lo_hz())*4294967296ULL+72000)/144000);
 if(!c5_iq_tx_key()){tx.fault=2;c5_iq_tx_release();return false;}
 power::last.keyed=true;
 uint32_t ps;asm volatile("csrrci %0,mstatus,8":"=r"(ps)::"memory");
 play(test);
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
 if(ds.lock){
   rx.locks++;rx.freq=ds.pilotHz;
 }
 if(!ds.raw && (l>2047||l< -2048||r>2047||r< -2048))rx.clip++;
 unsigned n=rx.n++;
 if(!goal){
   unsigned level=dma?ds.level:est::pcmrLevel(ds.level,ds.lock);
   return wire::rxFrame(bound(l),bound(r),level,ds.lock&&!ds.mono,ds.pilotHz,ds.blend);
 }
 if(n>=beginSample && n-beginSample<len){
   samples[n-beginSample][0]=ds.raw?l:bound(l);
   samples[n-beginSample][1]=ds.raw?r:bound(r);
 }
 return rx.n<goal;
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
bool runTx(uint64_t hz,unsigned apwr){
 return sendAudio(hz,apwr,false);
}
bool extraCommand(const char *line){
 if(power::command(line))return true;
 if(!strcmp(line,"RFPROFILE?") || !strcmp(line,"RFPROFILE 0") || !strcmp(line,"RFPROFILE 1")){
  if(line[9]==' ' && !c5_iq_tx_set_profile(line[10]=='1'))text("ERR BUSY\n");
  else info("OK RFPROFILE %u\n",unsigned(c5_iq_tx_profile()));
  return true;
 }
 if(!strcmp(line,"RFTABLE?")){
  C5TxStage row{};
  // Use the selected dial, without retuning the shared dual-band frontend.
  const uint64_t hz=tuned?tuned:channel;
  const bool valid=c5_iq_tx_preview(hz,&row);
  info("OK RFTABLE mhz=%u native=%u rf=%u bb=%u dc=%u wifi_trim=%d valid=%u\n",
       row.mhz,row.native_rf,row.rf,row.bb,row.dc_index,row.wifi_trim,unsigned(valid));
  text("OK RFTABLE END\n");return true;
 }
 if(!strcmp(line,"DIAG")){
  info("OK DIAG RX n=%u late=%u fault=%u\n",rx.n,rx.late,rx.fault);
  info("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_pairs=%u\n",rx.clip,rx.freq,rx.locks);
  info("OK DIAG LIMIT pairs=%u\n",ds.limited);
  info("OK DIAG RXGAIN index=%d mode=%s\n",dma?rxGain:int(est::rx_stats.gain),dma?"GDMA":"EST");
  if(!dma)info("OK DIAG AGC auto=%u min=%u max=%u peak=%u changes=%u\n",unsigned(rxGain<0),est::rx_stats.gainMin,est::rx_stats.gainMax,est::rx_stats.inputPeak,est::rx_stats.updates);
  info("OK DIAG TX n=%u under=%u late=%u fault=%u\n",tx.n,ingress.gaps,tx.late,tx.fault);
  info("OK DIAG TXIQ span=511 peak=%u clip=%u reason=%s\n",tx.worst,tx.clip,c5_iq_tx_error());
  power::diagnostics();
  const auto &s=*c5_iq_tx_last_stage();
  info("OK DIAG TXSTAGE profile=%u applied=%u mhz=%u native=%u rf=%u bb=%u dc=%u rf_word=%u bb_word=%u checked=%u\n",
       unsigned(c5_iq_tx_profile()),unsigned(s.calibrated),s.mhz,s.native_rf,s.rf,s.bb,
       s.dc_index,s.rf_word,s.bb_word,unsigned(s.checked));
  info("OK DIAG DRIVE limited=%u peak_code=%u\n",isb::dsp.limitedPairs,isb::dsp.peakCode);
  info("OK DIAG BLEND q8=%d accepted=%u rejected=%u\nOK DIAG END\n",requestedWidth,changes,invalidWidths);return true;
 }
 if(!strcmp(line,"ISB?")){
  info("OK ISB C5 R2 baud=%d dma=%u gain=%d lsb=%d order=%d txorder=%d fine=%d trim=%d build=2.1\n",BAUD,dma,rxGain,rxLsb,rxOrder,txOrder,0,0);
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
 int used=0;
 if(fields==4&&!strcmp(op,"TONE")&&sscanf(line,"TONE %6d %3d %2d %n",&f,&a,&b,&used)==3&&
    used>0&&!line[used]&&f>=-50000&&f<=50000&&a>=0&&a<=191&&(b==1||b==-1)){
   int keep=txOrder;txOrder=b;
   info("START TX\n");flush();
   sendAudio(channel+f,a,true);
   info("TX n=%u fault=%u clip=%u peak=%u late=%u reason=%s\n",tx.n,tx.fault,tx.clip,tx.worst,tx.late,c5_iq_tx_error());
   txOrder=keep;return true;
 }
 bool raw=!strcmp(op,"SAMP");
 if(fields==2&&(raw||!strcmp(op,"DEMOD"))&&f>=-50000&&f<=50000){
   goal=raw?32000:64000;len=raw?4096:4000;
   beginSample=goal/2-len/2;
   if(!listen(channel,f,"HQ",raw)){info("ERR START %u\n",rx.fault);goal=0;return true;}
   info("START RX\n");flush();capture();
   unsigned pairs=rx.n==goal?len:0;
   info("RX n=%u lock=%u freq=%d late=%u peak=%u clips=%u fault=%u active=%u elapsed=%u pairs=%u\n",
        rx.n,rx.locks,rx.freq,rx.late,rx.worst,rx.clip,rx.fault,rx.changes,dma?iqbus::st.elapsed:0,pairs);
   if(pairs)write(samples,pairs*4);
   goal=0;return true;
 }
 return false;
}
}
void isbService(){
 if(!wire::init(BAUD))return;
 if(c5_radio_init()!=ESP_OK){info("ERR PHY\n");return;}
 c5_radio_idle();
 for(;;)wire::poll();
}

