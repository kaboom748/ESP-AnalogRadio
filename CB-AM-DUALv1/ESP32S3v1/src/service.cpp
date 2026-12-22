// SPDX-License-Identifier: GPL-3.0-or-later
// Half-duplex dual AM, protocol 1.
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
}
#include "e32_tx_radio.h"
#include "WireAM.h"
#include "Estimator.h"

namespace {
int rxGain=-1,rxOrder=1;
isb::RxDSP ds;
struct Summary {
  unsigned n,fault,worst,late,locks,clip,changes;
  int freq;
  unsigned span,overruns;
};
Summary rx,tx;
struct TxProfile {
 unsigned slotPeak[8],maxCycles;
 unsigned apwr,rf,bb,base,dry,pairs,applied,checked,restored;
 unsigned center,lo,fracChanges,askChanges,askMin,askMax,previous,bins[4];
};
TxProfile power;
bool dryStream;
static bool verified;
void info(const char *fmt,...){
 char line[264];va_list ap;va_start(ap,fmt);
 int count=vsnprintf(line,sizeof(line),fmt,ap);va_end(ap);
 if(count>0)wire::write(line,(unsigned)count<sizeof(line)?(unsigned)count:sizeof(line)-1);
}
uint32_t target,fraction;
static FAST void timedPair(uint32_t code,const e32_nco_words_t *words,e32_nco_words_t &last){
 const unsigned k=code&15u;
 if(k<8u || k>11u || (code&~0x7f0fu)){tx.fault=10;++tx.clip;return;}
 const auto &v=words[k];
 const unsigned ask=(code>>8)&127u;
 const uint32_t gain=((0u-ask)&255u)<<10, mask=255u<<10;
 const uint32_t fine=v.fraction, primary=(v.primary&~mask)|gain, secondary=(v.secondary&~mask)|gain;
 // Finish composing all three values before waiting for the deadline.
 asm volatile(""::"a"(fine),"a"(primary),"a"(secondary):"memory");
 const unsigned ready=hw::tick();
 unsigned now=ready;
 while(int32_t(now-target)<0)now=hw::tick();
 const unsigned lag=now-target;
 if(lag>=hw::slotTicks){tx.fault=4;tx.worst=lag;++tx.late;return;}
 if(!dryStream)e32_tx_radio_write_am(fine,primary,secondary);
 last={fine,primary,secondary};
 if(lag>tx.worst)tx.worst=lag;
 if(lag>=32)++tx.overruns;
 ++power.bins[k-8u];
 unsigned &pk=power.slotPeak[power.pairs&7u];
 if(lag>pk)pk=lag;
 const int32_t cycles=int32_t(ready-target)+int32_t(hw::slotTicks+1);
 if(cycles>int32_t(power.maxCycles))power.maxCycles=unsigned(cycles);
 if(!power.pairs)power.askMin=ask;
 else {
   power.fracChanges+=((power.previous^code)&15u)!=0;
   power.askChanges+=(power.previous>>8)!=ask;
 }
 if(ask<power.askMin)power.askMin=ask;
 if(ask>power.askMax)power.askMax=ask;
 power.previous=code;
 ++power.pairs;
 // Bresenham on absolute deadlines. No phase reset at CCOUNT wrap.
 target+=hw::slotTicks;
 fraction+=hw::slotRemainder;
 if(fraction>=hw::slotDivisor){fraction-=hw::slotDivisor;++target;}
}
// CPU 0 owns UART credits, vector interpolation, phase and ASK rounding.
// Each published block contains eight synchronous RF decisions. CPU 1
// alone accesses the radio. Both run from internal RAM while streaming.
struct PolarBlock { uint32_t z[8]; };
struct StreamQueue {
 alignas(32) volatile uint32_t wr,done;
 alignas(32) volatile uint32_t rd;
 PolarBlock ring[128];
 unsigned warm,producerCycles;
};
static DRAM_ATTR StreamQueue queue;
static HOT void produce(void*) {
 auto &q=queue;
 if(e32_dram_load(&q.done))return;
 const uint32_t w=e32_dram_load(&q.wr);
 if(w-e32_dram_load(&q.rd)>=128)return;
 if(wire::txDone()){e32_dram_store(&q.done,1);return;}
 const unsigned start=hw::tick();
 auto &d=isb::dsp;
 auto &block=q.ring[w&127];
 if(q.warm){
   for(unsigned k=0;k<8;k++){
     const unsigned v=17280u-q.warm;
     d.fadeQ12=v>=7200u?4096:int(v*4096u/7200u);
     block.z[k]=d.render({0,0});--q.warm;
   }
 } else {
   const uint8_t *p=wire::next();
   const unsigned left=wire::Tail-wire::ingress.tail;
   d.fadeQ12=left>=900?4096:int(left*4096u/900u);
   for(unsigned k=0;k<4;k++){
     block.z[2*k]=d.render(d.even(d.z[k]));
     block.z[2*k+1]=d.render(d.midpoint());
   }
   d.load(p);
   d.stage1();d.stage2();
   ++tx.n;
 }
 const unsigned spent=hw::tick()-start;
 if(spent>q.producerCycles)q.producerCycles=spent;
 e32_dram_store(&q.wr,w+1);
}
static HOT void drain(){
 auto &q=queue;
 const auto *words=e32_tx_radio_words();
 e32_nco_words_t last{};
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
   for(unsigned j=0;j<8&&!tx.fault;j++)timedPair(block.z[j],words,last);
   e32_dram_store(&q.rd,++rd);
 }
 if(!dryStream){
   power.checked=power.pairs && e32_tx_radio_check_am(&last);
   if(!power.checked&&!tx.fault)tx.fault=5;
 }
}
static void playDual(){
 memset(&queue,0,sizeof(queue));
 queue.warm=wire::ingress.flow?17280u:0u;
 if(!e32_pcm_worker_start(produce,nullptr)){tx.fault=6;return;}
 const uint32_t saved=e32_tx_mask_local();
 e32_pcm_worker_go();
 drain();
 if(!dryStream)e32_tx_radio_gate_off();
 e32_pcm_worker_stop(false);
 e32_tx_restore_local(saved);
}
static bool sendAudio(uint64_t hz,unsigned apwr,bool flow){
 tx={};power={};wire::ingress={};
 queue.producerCycles=0;
 dryStream=wire::dryRequest;
 power.dry=dryStream;
 power.apwr=apwr;
 auto &d=isb::dsp;
 memset(&d,0,sizeof(d));
 d.monoTx=wire::monoRequest;
 if(!verified){tx.fault=9;return false;}
 if(hz<hw::minHz || hz>hw::maxHz || (!d.monoTx && hz+24000u>hw::maxHz) || apwr>191){
   tx.fault=1;return false;
 }
 // Flow control lets the HTML fill exactly one grant before RF setup.
 // Uncredited TXPCM is primed later so calibration cannot overrun UART0.
 if(flow && !wire::prime(true))return false;
 power.center=uint32_t(hz)+(d.monoTx?0u:12000u);
 power.base=e32_tx_radio_attenuation(uint8_t(apwr));
 tx.span=127;
 // FM APWR 191 occupies all seven attenuation bits. A constant ASK
 // value cannot carry AM. Refuse to key instead of emitting a tone.
 if(power.base>=127u){tx.fault=8;return false;}
 // DRYFLOW runs the same DSP without keying or accessing TX registers.
 if(!dryStream){
   if(!e32_tx_radio_prepare(power.center,uint8_t(apwr))){
     tx.fault=1;e32_tx_radio_release();hw::idle();return false;
   }
   power.lo=e32_tx_radio_lo_hz();
   uint16_t rf,bb,base;
   e32_tx_radio_power(&rf,&bb,&base);
   power.rf=rf;power.bb=bb;
   const int64_t err4=4*(int64_t(power.center)-power.lo)-
                      int64_t(E32_PCM_NCO_CENTER_X2)*E32_TX_NCO_STEP_HZ_X2;
   if(err4< -2000 || err4>2000 || base!=power.base)tx.fault=3;
   if(!tx.fault && !flow && !wire::prime(false))tx.fault=11;
   if(!tx.fault){
     e32_tx_radio_prime_am();
     if(!e32_tx_radio_key())tx.fault=2;
     else power.applied=1;
   }
 }
 if(!tx.fault){
   d.polar.reset(power.base);
   playDual();
 }
 if(!dryStream){
   power.restored=e32_tx_radio_release_checked();
   if(!power.restored){
     if(!tx.fault)tx.fault=5;
     hw::idle();
   }
 }
 s3_ulp_submit(tx.worst,tx.overruns,tx.late);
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
 if(ds.lock){rx.locks++;rx.freq=ds.carrierHz;}
 if(!ds.raw && (l>2047||l< -2048||r>2047||r< -2048))rx.clip++;
 ++rx.n;
 const unsigned level=est::pcmrLevel(ds.level,ds.carrier);
 return wire::rxFrame(bound(l),bound(r),level,ds.lock,ds.carrierHz,ds.stereo,ds.marker,ds.swapped);
}
static void capture(){
 // Request PIE ownership on the RX task before entering the timed section.
 asm volatile("ee.zero.q q0" ::: "memory");
 est::rx_run(process);est::rx_stop();
 rx.fault=est::rx_stats.fault;rx.late=est::rx_stats.late;
 rx.worst=est::rx_stats.peak;rx.changes=est::rx_stats.active;
}
}
namespace wire {
bool beginRx(uint64_t hz,int fine,const char* profile,bool raw){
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
  info("OK DIAG TXIQ span=%u lag32=%u peak=%u clip=%u reason=%s\n",tx.span,tx.overruns,tx.worst,tx.clip,tx.fault==8?"TX_ASK_RANGE":tx.fault?"FAULT":dryStream?"RAM":"OK");
  info("OK DIAG TXPOWER apwr=%u rf=%u bb=%u base=%u dry=%u peak_code=%u pairs=%u checked=%u restored=%u\n",
       power.apwr,power.rf,power.bb,power.base,power.dry,power.askMax,power.pairs,power.checked,power.restored);
  const auto &p=isb::dsp.polar;
  const unsigned writes=power.dry?0:power.pairs;
  info("OK DIAG NCO sync=1 ask_pdm=0 ask_mode=nearest fraction=%u ask_writes=%u ask_clamp=%u phase_limit=%u restored=%u center=%u lo=%u\n",
       writes,2u*writes,p.askClamped,p.phaseLimited,power.restored,power.center,power.lo);
  info("OK DIAG NCOSTATS k8=%u k9=%u k10=%u k11=%u frac_changes=%u ask_changes=%u ask_min=%u ask_max=%u producer_cycles=%u\n",
       power.bins[0],power.bins[1],power.bins[2],power.bins[3],power.fracChanges,power.askChanges,power.askMin,power.askMax,queue.producerCycles);
  const auto ulp=s3_ulp_stats();
  info("OK DIAG S3 simd=%u cores=2 ulp=%u blocks=%u missed=%u peak=%u dropped=%u\n",unsigned(verified),ulp.selftest_ok,ulp.blocks,ulp.missed_blocks,ulp.max_late_cycles,ulp.dropped);
  info("OK DIAG TXSTAGE profile=%u applied=%u rf=%u bb=%u checked=%u\n",
       1u,power.applied,power.rf,power.bb,power.checked);
  const unsigned *w=power.slotPeak;
  info("OK DIAG CLOCK iq_hz=%u nco_hz=%u writes=%u peak=%u cycles=%u p0=%u p1=%u p2=%u p3=%u p4=%u p5=%u p6=%u p7=%u build=2.2\n",
       hw::iqRate,hw::iqRate,power.pairs,tx.worst,power.maxCycles,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7]);
  text("OK DIAG DUAL depth_pct=85 spacing_hz=24000 tag_hz=16 tag_pct=5 tx_hz=36000 rx_hz=40000\nOK DIAG END\n");return true;
 }
 if(!strcmp(line,"AM?") || !strcmp(line,"ISB?")){
  info("OK AMDUAL %s R1 baud=%u dma=0 simd=1 cores=2 gain=%d order=%d fine=%d trim=0 iq_hz=288000 nco_hz=288000 build=2.2 tx=NCO2_ASK\n",hw::name,hw::baud,rxGain,rxOrder,fineHz);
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
 if(!wire::init(hw::baud))return;
 verified=isb::simdSelfTest();
 if(!verified){wire::text("ERR SIMD\n");return;}
 isb::LivePolar::init();
 s3_ulp_begin();
 if(hw::init()!=ESP_OK){info("ERR PHY\n");return;}
 hw::idle();
 for(;;)wire::poll();
}
