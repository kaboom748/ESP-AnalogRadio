// SPDX-License-Identifier: GPL-3.0-or-later
// Half-duplex CB SSB Stereo. The DSP and the on-air format match C5 ISB R11.
#include <Arduino.h>
#include <stdio.h>
#include <stdarg.h>
#include "Platform.h"
#include "e32_pcm_worker.h"
#include "e32_dram_cursor.h"
#include "s3_ulp.h"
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
struct TxProfile {
 unsigned apwr,rf,bb,coarse8,digital8,gainq20,dry,peakCode,pairs;
};
TxProfile power;
bool dryStream;
static bool verified;
// Channel 7 only. The original all-digital profile remains available for A/B.
// Half-range PBUS axes leave sufficient fixed-point headroom for +3 dB.
static unsigned drive8=24, appliedDrive8;
// Empirical Q14 image correction for channel 07, bank 1, hybrid TX only.
// Other boards can disable it with IQBAL 0 0 or supply a measured pair.
static int balanceReal=4, balanceImag=568;
unsigned goal,beginSample,len;
void info(const char *fmt,...){
 char line[264];va_list ap;va_start(ap,fmt);
 int count=vsnprintf(line,sizeof(line),fmt,ap);va_end(ap);
 if(count>0)wire::write(line,(unsigned)count<sizeof(line)?(unsigned)count:sizeof(line)-1);
}
static void mkTest(){
 for(int j=0;j<36;j++){
   unsigned l=int(lroundf(700.f*sinf(2.f*PI*j/36)))&4095u;
   unsigned r=int(lroundf(700.f*sinf(6.f*PI*j/36)))&4095u;
   auto *v=testpcm[j];v[0]=l;v[1]=(l>>8)|(r<<4);v[2]=r>>4;
 }
}
uint32_t target,fraction;
static FAST void timedPair(isb::Codes code){
 unsigned now;
 while(int32_t((now=hw::tick())-target)<0){}
 const unsigned lag=now-target;
 if(lag>tx.worst)tx.worst=lag;
 if(lag>=32)++tx.overruns;
 if(lag>=hw::slotTicks)++tx.late;
 if(lag>4*hw::slotTicks){tx.fault=4;return;}
 if(!dryStream)iq_tx_write(code.i,code.q*txOrder);
 unsigned a=unsigned(code.i<0?-code.i:code.i);
 unsigned b=unsigned(code.q<0?-code.q:code.q);
 if(a>power.peakCode)power.peakCode=a;
 if(b>power.peakCode)power.peakCode=b;
 ++power.pairs;
 // Bresenham on absolute deadlines. No phase reset at CCOUNT wrap.
 target+=hw::slotTicks;
 fraction+=hw::slotRemainder;
 if(fraction>=hw::slotDivisor){fraction-=hw::slotDivisor;++target;}
}
// The producer on CPU 0 owns UART credits, interpolation and vector filtering.
// Only CPU 1 touches the radio. Neither CPU accesses flash in the paced stream.
struct IqBlock { isb::Codes z[4]; };
struct StreamQueue {
 alignas(32) volatile uint32_t wr,done;
 alignas(32) volatile uint32_t rd;
 IqBlock ring[128];
 unsigned warm,pos;
 int nominal;
 bool test;
};
static DRAM_ATTR StreamQueue queue;
static void IRAM_ATTR produce(void*) {
 auto &q=queue;
 if(e32_dram_load(&q.done))return;
 const uint32_t w=e32_dram_load(&q.wr);
 if(w-e32_dram_load(&q.rd)>=128)return;
 if(q.test ? tx.n>=36000u : wire::txDone()){e32_dram_store(&q.done,1);return;}
 auto &d=isb::dsp;
 auto &block=q.ring[w&127];
 if(q.warm){
   for(unsigned k=0;k<4;k++){
     const unsigned v=q.warm>4032?0:4032-q.warm;
     d.gain=q.nominal/6+int(v*(q.nominal-q.nominal/6)/4032);
     block.z[k]=d.render({0,0});--q.warm;
   }
   d.gain=q.nominal;
 } else {
   const uint8_t *p=q.test ? testpcm[q.pos] : wire::next();
   if(!q.test){
     const unsigned left=wire::Tail-wire::ingress.tail;
     d.gain=left>=900?q.nominal:int(q.nominal*left/900);
   }
   for(unsigned k=0;k<4;k++)block.z[k]=d.render(d.z[k]);
   d.load(p);
   d.hilbertPart<0>();d.hilbertPart<1>();d.hilbertPart<2>();
   d.stage1();d.stage2();
   if(++q.pos==36)q.pos=0;
   ++tx.n;
 }
 e32_dram_store(&q.wr,w+1);
}
static HOT void drain(){
 auto &q=queue;
 const unsigned started=hw::tick();
 while(e32_dram_load(&q.wr)<64 && !e32_dram_load(&q.done)){
   if(hw::tick()-started>hw::cpuHz/20){tx.fault=6;return;}
 }
 target=hw::tick()+hw::slotTicks*2;fraction=0;
 unsigned rd=0;
 while(!tx.fault){
   if(rd==e32_dram_load(&q.wr)){
     if(e32_dram_load(&q.done) && rd==e32_dram_load(&q.wr))break;
     if(int32_t(hw::tick()-target)>int32_t(hw::slotTicks)){tx.fault=7;break;}
     continue;
   }
   const auto &block=q.ring[rd&127];
   for(unsigned j=0;j<4&&!tx.fault;j++)timedPair(block.z[j]);
   if(!dryStream && !iq_tx_ok())tx.fault=5;
   e32_dram_store(&q.rd,++rd);
 }
 if(!dryStream && iq_tx_ok())iq_tx_write(0,0);
 if(!dryStream && !iq_tx_ok())tx.fault=5;
}
static void playDual(bool test){
 memset(&queue,0,sizeof(queue));
 queue.test=test;queue.nominal=isb::dsp.gain;
 queue.warm=(!test&&wire::ingress.flow)?8640u:0u;
 if(!e32_pcm_worker_start(produce,nullptr)){tx.fault=6;return;}
 const uint32_t saved=e32_tx_mask_local();
 e32_pcm_worker_go();
 drain();
 e32_pcm_worker_stop(false);
 e32_tx_restore_local(saved);
}
static bool sendAudio(uint64_t hz,unsigned apwr,bool test){
 tx={}; power={};appliedDrive8=0;
 dryStream=!test&&wire::dryRequest;
 power.dry=dryStream;
 power.apwr=apwr;
 if(!verified){tx.fault=9;return false;}
 if(test)mkTest();
 if(hz<hw::minHz || hz>hw::maxHz || apwr>isb::txApwrMax){tx.fault=1;return false;}
 if(!dryStream&&!iq_tx_prepare(hz,apwr)){tx.fault=1;iq_tx_release();return false;}
 // DRYFLOW has no TX preparation, no radio writes and no TX clock.
 const uint64_t lo=dryStream?hz-20000u:iq_tx_lo_hz();
 tx.span=dryStream?255u:iq_tx_limit();
 if(!dryStream){
   power.rf=iq_tx_rf();power.bb=iq_tx_bb();power.coarse8=iq_tx_atten8();
 }
 if(power.coarse8>apwr){tx.fault=8;iq_tx_release();return false;}
 power.digital8=apwr-power.coarse8;
 if(lo>hz || hz-lo<19000 || hz-lo>21000 || !tx.span || tx.span>511){
   tx.fault=3;iq_tx_release();return false;
 }
 auto &d=isb::dsp;
 memset(&d,0,sizeof(d));
 d.limit=tx.span;
 if(hz==channel && iq_tx_bank()==1 && iq_tx_is_hybrid()){
   d.balanceReal=balanceReal;d.balanceImag=balanceImag;
 }
 appliedDrive8=(hz==channel && iq_tx_bank()==1 && iq_tx_is_hybrid())?drive8:0;
 d.gain=isb::apwrGain(power.digital8,2660,d.limit,511);
 if(appliedDrive8)
   d.gain=int(float(d.gain)*powf(10.f,float(appliedDrive8)/160.f)+.5f);
 // The feedback quantizer's int32 accumulator is proven only up to this limit.
 if(d.gain>(2660<<(isb::txFraction-16))){tx.fault=8;iq_tx_release();return false;}
 d.safePeak=d.gain>0?int((unsigned(d.limit-2)*isb::txUnit)/unsigned(d.gain)):0;
 if(d.gain<=0){tx.fault=8;iq_tx_release();return false;}
 power.gainq20=unsigned(d.gain);
 d.step=hw::phaseStep(hz,lo);
 if(!dryStream&&!iq_tx_key()){tx.fault=2;iq_tx_release();return false;}
 playDual(test);
 if(!dryStream){
   iq_tx_release();
   if(strcmp(iq_tx_error(),"OK"))tx.fault=5;
 }
 s3_ulp_submit(tx.worst,tx.overruns,tx.late);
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
 if(!strcmp(line,"DIAG")){
  const auto &ag=est::rx_stats;
  info("OK DIAG RX n=%u late=%u fault=%u\n",rx.n,rx.late,rx.fault);
  info("OK DIAG RXRF pcm_clipped=%u cfo=%d lock_pairs=%u\n",rx.clip,rx.freq,rx.locks);
  info("OK DIAG LIMIT pairs=%u\n",ds.limited);
  info("OK DIAG RXGAIN index=%u mode=EST\n",ag.gain);
  info("OK DIAG IQ window=%u retries=%u stale=%u cycles=%u\n",ag.window,ag.retries,ag.stale,ag.cycles);
  info("OK DIAG AGC auto=%u min=%u max=%u peak=%u changes=%u\n",unsigned(rxGain<0),ag.gainMin,ag.gainMax,ag.inputPeak,ag.updates);
  info("OK DIAG TX n=%u under=%u late=%u fault=%u\n",tx.n,ingress.gaps,tx.late,tx.fault);
  info("OK DIAG IQBAL real=%d imag=%d appliedReal=%d appliedImag=%d\n",balanceReal,balanceImag,isb::dsp.balanceReal,isb::dsp.balanceImag);
  info("OK DIAG DRIVE hybrid=%u drive8=%u applied8=%u limited=%u\n",unsigned(iq_tx_is_hybrid()),drive8,appliedDrive8,isb::dsp.limitedPairs);
  info("OK DIAG TXIQ span=%u lag32=%u peak=%u clip=%u reason=%s\n",tx.span,tx.overruns,tx.worst,tx.clip,dryStream?"RAM":iq_tx_error());
  info("OK DIAG TXPOWER apwr=%u rf=%u bb=%u coarse8=%u digital8=%u gainq20=%u dry=%u bank=%u peak_code=%u pairs=%u\n",power.apwr,power.rf,power.bb,power.coarse8,power.digital8,power.gainq20,power.dry,iq_tx_bank(),power.peakCode,power.pairs);
  const auto ulp=s3_ulp_stats();
  info("OK DIAG S3 simd=%u cores=2 ulp=%u blocks=%u missed=%u peak=%u dropped=%u\n",unsigned(verified),ulp.selftest_ok,ulp.blocks,ulp.missed_blocks,ulp.max_late_cycles,ulp.dropped);
  info("OK DIAG BLEND q8=%d accepted=%u rejected=%u\nOK DIAG END\n",requestedWidth,changes,invalidWidths);return true;
 }
 if(!strcmp(line,"ISB?")){
  info("OK ISB %s R1 baud=%u dma=0 simd=1 cores=2 gain=%d order=%d txorder=%d fine=%d trim=0\n",hw::name,hw::baud,rxGain,rxOrder,txOrder,fineHz);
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
 // Reference mode uses native RF/BB and all-digital APWR. Reset on boot.
 if(fields==3 && !strcmp(op,"IQBAL") && f>=-1024 && f<=1024 && a>=-1024 && a<=1024){
   balanceReal=f;balanceImag=a;
   info("OK IQBAL %d %d\n",f,a);return true;
 }
 if(fields==2 && !strcmp(op,"DRIVE8") && f>=0 && f<=24){
   drive8=unsigned(f);info("OK DRIVE8 %u\n",drive8);return true;
 }
 if(!strcmp(line,"HYBRID 0") || !strcmp(line,"HYBRID 1")){
   if(iq_tx_hybrid(line[7]=='1'))info("OK HYBRID %u\n",unsigned(iq_tx_is_hybrid()));
   else text("ERR BUSY\n");
   return true;
 }
 if(fields==2 && !strcmp(op,"IQPROBE") && f>=0 && f<=191){
   bool ok=verified && iq_tx_prepare(channel,unsigned(f));
   const unsigned span=iq_tx_limit();
   if(ok)ok=iq_tx_probe();
   iq_tx_release();
   ok=ok&&!strcmp(iq_tx_error(),"OK");
   info("%s IQPROBE bank=%u span=%u rf=%u bb=%u coarse8=%u reason=%s\n",
        ok?"OK":"ERR",iq_tx_bank(),span,iq_tx_rf(),iq_tx_bb(),iq_tx_atten8(),iq_tx_error());
   return true;
 }
 if(fields==2&&!strcmp(op,"BANK")&&(f==1||f==2)){
   if(iq_tx_set_bank(unsigned(f)))info("OK BANK %u\n",iq_tx_bank());else text("ERR BANK\n");
   return true;
 }
 // Bench only. Bound TX to one second and reject any trailing input.
 int used=0;
 if(fields==4&&!strcmp(op,"TONE") && sscanf(line,"TONE %d %d %d %n",&f,&a,&b,&used)==3 &&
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
 verified=isb::simdSelfTest();
 if(!verified){wire::text("ERR SIMD\n");return;}
 s3_ulp_begin();
 if(hw::init()!=ESP_OK){info("ERR PHY\n");return;}
 hw::idle();
 for(;;)wire::poll();
}
