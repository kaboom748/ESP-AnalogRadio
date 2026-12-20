#pragma once
#include "Bus.h"
#include "Dsp.h"
namespace isb {
constexpr unsigned FIFO=0x60000000u,URAW=FIFO+4,UCLR=FIFO+16,UST=FIFO+28;
constexpr unsigned CYC_MS=160000,PAIRS=108,LEN=362,RING=64,GRANT=48,PRIME=32;
constexpr unsigned TAIL=5400; // 150 ms for a host pause and interpolation drain
constexpr unsigned UART_ERRORS=0x1cu;
static_assert(GRANT<RING && (RING&(RING-1))==0);
alignas(8) static uint8_t buf[RING][LEN];
enum Fault : unsigned {GOOD,BAD_UART,BAD_MARK,BAD_INDEX,OVERFLOW,DEADLINE,TRUNCATED,
                       NO_AUDIO,RF_SETUP,RF_RESTORE};
struct Stream {
  unsigned loaded,used,at,pos,seen,err,late,worst,phasePeak[4],samples;
  uint32_t next,frac,x0,y0;
  unsigned radius,gaps,jitter[4];
  char grant[32];
  unsigned out,end;
  FAST void eat(uint8_t v) {
    if(loaded-used>=RING){err=OVERFLOW;return;}
    uint8_t *p=buf[loaded&(RING-1)];
    p[at++]=v; seen++;
    if(at==8){
      if(p[0]!='P'||p[1]!='C'||p[2]!='M'||p[3]!='T')err=BAD_MARK;
      uint32_t idx=p[4]|(p[5]<<8)|(p[6]<<16)|(uint32_t(p[7])<<24);
      if(idx!=loaded*PAIRS)err=BAD_INDEX;
    }
    if(at==LEN){at=0;loaded++;}
  }
  // Never scan the payload for control words. Bytes 332..361 are padding to us.
  HOT void uart() {
    unsigned s=rd(UST);
    unsigned n=s&255;
    if(rd(URAW)&UART_ERRORS){err=BAD_UART;return;}
    if(n>3)n=3;
    while(n-- && !err)eat(uint8_t(rd(FIFO)));
    if(out<end && ((s>>16)&255)<115){
      wr(FIFO,grant[out++]);
      if(out<end)wr(FIFO,grant[out++]);
      if(out<end)wr(FIFO,grant[out++]);
    }
  }
  HOT void credit() {
    unsigned v=used+GRANT;
    unsigned j=30;
    grant[31]='\n';
    do { unsigned q=v/10; grant[j--]=char('0'+v-10*q);v=q; } while(v);
    // Prefix stored in RAM, never format a string in the output loop.
    for(unsigned k=0;k<14;k++)grant[j-13+k]=prefix[k];
    out=j-13;end=32;
  }
  char prefix[15];
  bool prime(){
    memcpy(prefix,"OK PCM CREDIT ",15);
    unsigned start=tick();
    for(unsigned i=0;i<404;i++){
      while(((rd(UST)>>16)&255)>=120)if(tick()-start>20*CYC_MS){err=BAD_UART;return false;}
      wr(FIFO,i<400?0:0xef);
    }
    credit();
    unsigned t=tick(),last=t;
    bool repeated=false;
    while(!err){
      unsigned prev=seen;
      uart();
      if(seen!=prev)last=tick();
      if(!seen && !repeated && tick()-t>50*CYC_MS){credit();repeated=true;}
      if(loaded>=PRIME)return true;
      if(loaded && tick()-last>60*CYC_MS && !at)return true;
      if(tick()-t>1200*CYC_MS){err=seen?TRUNCATED:NO_AUDIO;break;}
      if((tick()-last)>100*CYC_MS && seen){err=TRUNCATED;break;}
      wr(0x60000914u,0x73);
    }
    return false;
  }
  template<unsigned K> FAST void slot(IQ u){
    Codes v=dsp.render(u);
    if(unsigned(abs(v.i))>radius)radius=abs(v.i);
    if(unsigned(abs(v.q))>radius)radius=abs(v.q);
    uint32_t x=x0+32*v.i,y=y0-32*v.q;
    unsigned now;
    while(int32_t((now=tick())-next)<0){}
    wr(PC,x|2);wr(PC,x);wr(PC,y|2);wr(PC,y);
    unsigned lag=now-next;
    if(lag>phasePeak[K])phasePeak[K]=lag;
    if(lag>worst)worst=lag;
    if(lag>12)jitter[K]++;
    if(lag>=1111)late++;
    if(lag>4444)err=DEADLINE;
    // 160 MHz / 144 kHz = 1111 + 1/9 cycles, even across CCOUNT wrap.
    next+=1111;
    if(++frac==9){frac=0;next++;}
  }
  HOT void run(unsigned cx,unsigned cy) {
    uint32_t lane=(rd(PC)&0xffff0001u)|(2u<<14);
    x0=lane+32*cx; y0=lane+32*cy+4;
    unsigned tail=0;
    const int nominal=dsp.gain;
    next=tick()+1200;
    // Key with a smooth 25 ms envelope. Keep servicing the UART while
    // the carrier and 25 Hz pilot precede the first PCM pair by 60 ms.
    for(unsigned j=0;j<8640 && !err;++j){
      if(j<3600)dsp.gain=int((j+1)*nominal/3600);
      slot<0>({0,0});
      uart();
    }
    dsp.gain=nominal;
    while(!err){
      slot<0>(dsp.z[0]);
      uart();
      const uint8_t *v=nullptr;
      if(loaded!=used){
        v=buf[used&(RING-1)]+8+pos*3;
        if(tail){gaps+=TAIL-tail;tail=0;}
      }
      else if(!tail)tail=TAIL;
      dsp.gain=tail && tail<900?int(nominal*tail/900):nominal;
      dsp.load(v);
      slot<1>(dsp.z[1]);
      // One copy 1.5 ms later. v14 checks the unsigned advance, so a
      // redundant line recovers a dropped character without adding credit.
      if(!tail && (pos==1 || pos==55) && (used&7)==0 && used)credit();
      slot<2>(dsp.z[2]);
      uart();
      dsp.stage1();
      slot<3>(dsp.z[3]);
      dsp.stage2();
      if(tail){
        if(!--tail){if(at)err=TRUNCATED;break;}
      }else{
        samples++;
        if(++pos==PAIRS){
          pos=0; ++used;
          wr(0x60000914u,0x73);
          // TX is sustained only by contiguous PCMT frames, never by a latched carrier.
        }
      }
    }
    dsp.gain=nominal;
    wr(PC,x0|2);wr(PC,x0);wr(PC,y0|2);wr(PC,y0);
  }
};
static Stream stream;
} // namespace isb

