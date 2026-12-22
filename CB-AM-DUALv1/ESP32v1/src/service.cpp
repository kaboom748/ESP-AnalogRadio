// SPDX-License-Identifier: GPL-3.0-or-later
// Half-duplex dual AM, protocol 1.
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
#include "e32_tx_radio.h"
#include "e32_pcm_worker.h"
#include "e32_dram_cursor.h"
#include "soc/dport_access.h"
#include "WireAM.h"
#include "Estimator.h"

namespace {
constexpr unsigned channel=2442312500u;
int rxGain=-1,rxOrder=1;
isb::RxDSP ds;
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
// Each block is one 36 kHz stereo sample. CPU0 owns the UART, both
// interpolation paths and the polar encoder. CPU1 owns the RF registers.
constexpr uint32_t Fraction=0x600050a8u,Tone1=0x600060b8u,Tone2=0x600060bcu;
constexpr uint32_t AskMask=0xffu<<10,Gate=1u<<18;
constexpr unsigned SlotsPerPcm=hw::iqRate/36000u;
static_assert(SlotsPerPcm==8 && hw::slotTicks==833);
struct Plan { uint32_t cell[SlotsPerPcm]; };
struct Pipe {
 alignas(32) volatile uint32_t wr,done;
 alignas(32) volatile uint32_t rd;
 Plan ring[128];
 unsigned warm,producerCycles;
};
static DRAM_ATTR Pipe pipeTx;
struct TxProfile {
 unsigned slotPeak[8],maxCycles;
 unsigned apwr,rf,bb,base,center,lo,applied,checked,restored;
 unsigned pairs,fracChanges,askChanges,bins[4],askMin,askMax,prevK,prevAsk;
 uint32_t oldT1,oldT2,oldFrac;
};
static TxProfile power;
static HOT void produce(void*) {
 auto &q=pipeTx;
 if(e32_dram_load(&q.done))return;
 const uint32_t w=e32_dram_load(&q.wr);
 if(w-e32_dram_load(&q.rd)>=128)return;
 if(wire::txDone()){e32_dram_store(&q.done,1);return;}
 const uint32_t start=hw::tick();
 auto &d=isb::dsp;
 auto &b=q.ring[w&127];
 if(q.warm){
   // Nonzero lead only on flow-controlled streams, with a 25 ms ramp.
   for(unsigned k=0;k<SlotsPerPcm;k++){
     const unsigned n=17280u-q.warm--;
     const int fade=n<7200u?int((4096u*n)/7200u):4096;
     b.cell[k]=d.render({0,0},fade);
   }
 }else{
   wire::service();
   wire::service();
   const uint8_t *p=wire::next();
   wire::pumpCredit();
   const unsigned left=wire::Tail-wire::ingress.tail;
   const int fade=left>=900u?4096:int((4096u*left)/900u);
   d.interpolate(p);
   for(unsigned k=0;k<4;k++){
     b.cell[2*k]=d.render(d.even(d.z[k]),fade);
     b.cell[2*k+1]=d.render(d.midpoint(),fade);
   }
   ++tx.n;
 }
 const unsigned spent=hw::tick()-start;
 if(spent>q.producerCycles)q.producerCycles=spent;
 e32_dram_store(&q.wr,w+1);
}

// Adapt the FM V4 absolute-deadline writer. Both K fields move on a
// single Fraction store. ASK has two consecutive MMIO stores with the
// same signed attenuation. Preserve each NCO's own gate and coarse bits.
static FAST unsigned writeCell(unsigned deadline,unsigned frac,unsigned a,unsigned b){
 uint32_t now,lag;
 asm volatile(
   "1: rsr.ccount %[now]\n\t"
   "sub %[lag], %[now], %[deadline]\n\t"
   "bltz %[lag], 1b\n\t"
   "movi %[now], %[ticks]\n\t"
   "bgeu %[lag], %[now], 2f\n\t"
   "memw\n\t"
   "s32i %[frac], %[fine], 0\n\t"
   "s32i %[a], %[tone], 0\n\t"
   "s32i %[b], %[tone], 4\n\t"
   "memw\n\t"
   "2:\n\t"
   :[now]"=&a"(now),[lag]"=&a"(lag)
   :[deadline]"a"(deadline),[ticks]"i"(hw::slotTicks),[frac]"a"(frac),
    [fine]"a"(Fraction),[tone]"a"(Tone1),[a]"a"(a),[b]"a"(b)
   :"memory");
 return lag;
}
static HOT void drain(){
 auto &q=pipeTx;
 const auto *words=e32_tx_radio_words();
 const unsigned base1=words[E32_SYNC_INITIAL_K].primary&~AskMask;
 const unsigned base2=words[E32_SYNC_INITIAL_K].secondary&~AskMask;
 const unsigned started=hw::tick();
 while(e32_dram_load(&q.wr)<64 && !e32_dram_load(&q.done)){
   if(hw::tick()-started>hw::cpuHz/20u){tx.fault=6;return;}
 }
 unsigned target=hw::tick()+2*hw::slotTicks,rem=0,rd=0;
 while(!tx.fault){
   if(rd==e32_dram_load(&q.wr)){
     if(e32_dram_load(&q.done) && rd==e32_dram_load(&q.wr))break;
     if(int32_t(hw::tick()-target)>0){tx.fault=7;break;}
     continue;
   }
   const auto &block=q.ring[rd&127];
   for(unsigned j=0;j<SlotsPerPcm;++j){
     const unsigned code=block.cell[j];
     const unsigned k=code&15u,ask=code>>8;
     if(k<8u||k>11u||(code&~0x7f0fu)){tx.fault=8;++tx.clip;return;}
     const unsigned attenuation=((0u-ask)&255u)<<10;
     const unsigned frac=words[k].fraction;
     const int32_t used=int32_t(hw::tick()-target)+int32_t(hw::slotTicks+1);
     const unsigned lag=writeCell(target,frac,base1|attenuation,base2|attenuation);
     if(lag>tx.worst)tx.worst=lag;
     if(lag>power.slotPeak[j])power.slotPeak[j]=lag;
     if(used>int32_t(power.maxCycles))power.maxCycles=unsigned(used);
     if(lag>=32)++tx.overruns;
     if(lag>=hw::slotTicks){tx.fault=4;++tx.late;return;}
     ++power.pairs;++power.bins[k-8];
     power.fracChanges+=(k!=power.prevK);power.prevK=k;
     power.askChanges+=(ask!=power.prevAsk);power.prevAsk=ask;
     if(ask<power.askMin)power.askMin=ask;
     if(ask>power.askMax)power.askMax=ask;
     target+=hw::slotTicks;rem+=hw::slotRemainder;
     if(rem>=hw::slotDivisor){rem-=hw::slotDivisor;++target;}
   }
   e32_dram_store(&q.rd,++rd);
 }
}
static void playDual(){
 e32_stream_record_start();
 if(!e32_pcm_worker_start(produce,nullptr)){tx.fault=6;return;}
 const uint32_t saved=e32_tx_mask_local();
 e32_pcm_worker_go();
 drain();
 e32_tx_radio_gate_off();
 e32_pcm_worker_pause();
 const bool rearm=e32_stream_prepare_leave();
 e32_pcm_worker_stop(rearm);
 e32_tx_restore_local(saved);
 if(rearm)e32_stream_catchup_ticks();
}
static bool finishTx(){
 e32_tx_radio_release();
 const uint32_t a=DPORT_REG_READ(Tone1),b=DPORT_REG_READ(Tone2);
 power.restored=unsigned(a==(power.oldT1&~Gate) && b==(power.oldT2&~Gate) &&
                         DPORT_REG_READ(Fraction)==power.oldFrac);
 if(!power.restored){hw::idle();tx.fault=5;}
 return !tx.fault;
}
static bool sendAudio(uint64_t hz,unsigned apwr,bool flow){
 tx={};power={};wire::ingress={};
 power.apwr=apwr;
 if(hz<hw::minHz || hz>hw::maxHz || apwr>191u ||
    (!wire::monoRequest && hz+24000u>hw::maxHz)){tx.fault=1;return false;}
 // The universal panel supplies complete credited frames before keying.
 // Legacy uncredited TXPCM must finish the slow calibration before READY.
 if(flow && !wire::prime(true))return false;
 power.center=unsigned(hz)+(wire::monoRequest?0u:12000u);
 power.oldT1=DPORT_REG_READ(Tone1);power.oldT2=DPORT_REG_READ(Tone2);
 power.oldFrac=DPORT_REG_READ(Fraction);
 if(!e32_tx_radio_prepare(power.center,uint8_t(apwr))){tx.fault=1;return finishTx();}
 uint16_t rf,bb,base;
 e32_tx_radio_power(&rf,&bb,&base);
 power.rf=rf;power.bb=bb;power.base=base;
 power.lo=e32_tx_radio_lo_hz();
 // The maximum ASK attenuation has no neighbouring code for AM.
 if(base>=127u){tx.fault=9;return finishTx();}
 if(power.lo!=e32_nco_lo_hz(power.center,E32_PCM_NCO_CENTER_X2)){
   tx.fault=3;return finishTx();
 }
 auto &d=isb::dsp;
 memset(&d,0,sizeof(d));d.monoTx=wire::monoRequest;d.polar.reset(base);
 memset(&pipeTx,0,sizeof(pipeTx));
 pipeTx.warm=flow?17280u:0u;
 power.askMin=127;power.prevAsk=base;power.prevK=E32_SYNC_INITIAL_K;
 if(!flow&&!wire::prime(false)){finishTx();return false;}
 if(!e32_tx_radio_key()){tx.fault=2;return finishTx();}
 power.applied=power.checked=1;
 playDual();
 return finishTx();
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
 if(ds.lock){rx.locks++;rx.freq=ds.carrierHz;}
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
bool runTx(uint64_t hz,unsigned apwr,bool flow){return sendAudio(hz,apwr,flow);}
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
  info("OK DIAG TXIQ span=127 lag32=%u peak=%u clip=%u reason=%s\n",tx.overruns,tx.worst,tx.clip,tx.fault==9?"TX_ASK_RANGE":tx.fault?"NCO_FAULT":"OK");
  info("OK DIAG TXPOWER apwr=%u rf=%u bb=%u base=%u checked=%u restored=%u pairs=%u\n",
       power.apwr,power.rf,power.bb,power.base,power.checked,power.restored,power.pairs);
  info("OK DIAG TXSTAGE profile=1 applied=%u checked=%u rf=%u bb=%u\n",
       power.applied,power.checked,power.rf,power.bb);
  const auto &p=isb::dsp.polar;
  info("OK DIAG NCO sync=1 ask_pdm=0 ask_mode=nearest fraction=%u ask_writes=%u ask_clamp=%u phase_limit=%u restored=%u center=%u lo=%u\n",
       power.pairs,2u*power.pairs,p.askClamped,p.phaseLimited,power.restored,power.center,power.lo);
  info("OK DIAG NCOSTATS k8=%u k9=%u k10=%u k11=%u frac_changes=%u ask_changes=%u ask_min=%u ask_max=%u producer_cycles=%u\n",
       power.bins[0],power.bins[1],power.bins[2],power.bins[3],power.fracChanges,power.askChanges,power.askMin,power.askMax,pipeTx.producerCycles);
  const unsigned *w=power.slotPeak;
  info("OK DIAG CLOCK iq_hz=%u nco_hz=%u writes=%u peak=%u cycles=%u p0=%u p1=%u p2=%u p3=%u p4=%u p5=%u p6=%u p7=%u build=2.2\n",
       hw::iqRate,hw::iqRate,power.pairs,tx.worst,power.maxCycles,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7]);
  text("OK DIAG DUAL depth_pct=85 spacing_hz=24000 tag_hz=16 tag_pct=5 tx_hz=36000 rx_hz=40000\nOK DIAG END\n");return true;
 }
 if(!strcmp(line,"AM?") || !strcmp(line,"ISB?")){
  info("OK AMDUAL %s R1 baud=%u dma=0 gain=%d order=%d fine=%d nco_hz=288000 build=2.2 tx=NCO2_ASK\n",hw::name,hw::baud,rxGain,rxOrder,fineHz);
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
#if ISB_BENCH_UART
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
#endif
 return false;
}
}
void amService(){
 if(!wire::init(hw::baud))return;
 isb::LivePolar::init();
 if(hw::init()!=ESP_OK){info("ERR PHY\n");return;}
 hw::idle();
 for(;;)wire::poll();
}
