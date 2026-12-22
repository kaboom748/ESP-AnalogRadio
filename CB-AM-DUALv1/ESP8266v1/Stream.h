#pragma once
#include "Bus.h"
#include "Dsp.h"
namespace isb {
constexpr unsigned FIFO=0x60000000u,URAW=FIFO+4,UCLR=FIFO+16,UST=FIFO+28;
constexpr unsigned TX_CYC_MS=320000,PAIRS=108,LEN=362,RING=64,GRANT=48,PRIME=32;
constexpr unsigned TAIL=5400; // 150 ms for a host pause and interpolation drain
constexpr unsigned UART_ERRORS=0x1cu;
static_assert(GRANT<RING && (RING&(RING-1))==0);
alignas(8) static uint8_t buf[RING][LEN];
enum Fault : unsigned {GOOD,BAD_UART,BAD_MARK,BAD_INDEX,OVERFLOW,DEADLINE,TRUNCATED,
                       NO_AUDIO,RF_SETUP,RF_RESTORE};
struct Stream {
  unsigned loaded,used,at,pos,seen,err,late,worst,phasePeak[4],samples;
  uint32_t next,frac,x0,y0;
  unsigned gaps,writes;
  uint32_t desired,actual,inc;
  int phaseResidual,lossQ,lossDelta;
  unsigned lastK,appliedK;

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
    if(n)eat(uint8_t(rd(FIFO)));
    if(out<end && ((s>>16)&255)<115){
      const unsigned k=out++;
      wr(FIFO,k<14?prefix[k]:grant[k-14+digit]);
    }
  }
  unsigned acknowledged,digit;
  HOT void credit() {
    // Advance the cumulative credit in ASCII once per eight frames.
    // Repeats reuse the same digits. No software divide in timed code.
    if(used!=acknowledged){
      acknowledged=used;
      unsigned k=30, add=8;
      for(;;){
        unsigned v=unsigned(grant[k]-'0')+add;
        if(v<10){grant[k]=char('0'+v);break;}
        grant[k]=char('0'+v-10);
        if(k==digit){
          grant[--digit]='1';

          break;
        }
        --k;add=1;
      }
    }
    out=0;end=14+32-digit;
  }
  char prefix[15];
  HOT bool prime(){
    static_assert(GRANT==48, "initial credit string");
    digit=29;grant[29]='4';grant[30]='8';grant[31]='\n';
    unsigned start=tick();
    for(unsigned i=0;i<404;i++){
      while(((rd(UST)>>16)&255)>=120)if(tick()-start>20*TX_CYC_MS){err=BAD_UART;return false;}
      wr(FIFO,i<400?0:0xef);
    }
    credit();
    unsigned t=tick(),last=t;
    bool repeated=false;
    while(!err){
      unsigned prev=seen;
      uart();
      if(seen!=prev)last=tick();
      if(!seen && !repeated && tick()-t>50*TX_CYC_MS){credit();repeated=true;}
      if(loaded>=PRIME)return true;
      if(loaded && tick()-last>60*TX_CYC_MS && !at)return true;
      if(tick()-t>1200*TX_CYC_MS){err=seen?TRUNCATED:NO_AUDIO;break;}
      if((tick()-last)>100*TX_CYC_MS && seen){err=TRUNCATED;break;}
      wr(0x60000914u,0x73);
    }
    return false;
  }
  // A common phase integrator controls both NCOs, with K=2 at the
  // midpoint and one 156250 Hz step in either direction. Absolute
  // deadlines advance by exactly 2500 cycles for every nine writes.
  FAST void cell(unsigned index){
    constexpr int step=int((156250LL*(1<<24)+576000)/1152000);
    desired+=inc;
    // Fractional phase feedback spreads coherent phase quantization.
    const int correction=(int32_t(desired-actual)>>8)+phaseResidual;
    const int delta=correction>step/2?1:correction< -step/2?-1:0;
    const int applied=delta*step;
    phaseResidual=(correction-applied)>>1;
    actual+=uint32_t(applied)<<8;
    unsigned k=unsigned(delta+2);
    // Evaluate the interpolated Q10 envelope at the center of the
    // cell. Round once, without carrying any error into the next cell.
    const int center=lossQ+(lossDelta>>1);
    lossQ+=lossDelta;
    const unsigned loss=(unsigned(center)+512u)>>10;
    const unsigned cmd=(unsigned(uint8_t(0u-loss))<<10)|k;
    const unsigned a=x0|cmd,b=y0|cmd;
    unsigned lag;
    __asm__ volatile(
      "1: rsr.ccount %0\n\t"
      "sub %0,%0,%1\n\t"
      "bltz %0,1b\n\t"
      "s32i %2,%4,0\n\ts32i %3,%4,4\n\tmemw"
      : "=&a"(lag) : "a"(next),"a"(a),"a"(b),"a"(T1):"memory");
    // A delayed store extends the old K and shortens the new one.
    // At 320 MHz, one K (156250 Hz) advances 2^21 Q32 units/cycle.
    // Carry the measured phase error forward without altering ASK.
    actual+=((appliedK-k)*lag)<<21;
    appliedK=k;
    frac+=7;
    const int carry=frac>=9;
    frac-=unsigned(carry*9);
    next+=277+carry;

    // Sample modulation statistics on the third cell of each quartet.
    if((index&3u)==2){
      if(loss<dsp.minAsk)dsp.minAsk=loss;
      if(loss>dsp.maxAsk)dsp.maxAsk=loss;
      dsp.transitions+=k!=lastK;lastK=k;
    }
    const unsigned sub=index&3u;

    if(lag>phasePeak[sub])phasePeak[sub]=lag;

    if(lag>=277)++late;
    if((index&3)==3){
      writes+=4;
      if(lag>1111)err=DEADLINE;
    }
  }
  HOT void slot(IQ u,unsigned k){
    const unsigned j=k<<2;
    cell(j);dsp.project(u);
    cell(j+1);dsp.normalize();
    // Three polls per four slots give 216000 polls/s on a
    // serial link with at most 150000 bytes/s at 1.5 Mbaud.
    cell(j+2);dsp.polar();if(k&3)uart();
    cell(j+3);
    // Unwrap towards the next point along the shorter arc. Four
    // subintervals share one audio target and carry all phase residue.
    inc=uint32_t(int32_t((uint32_t(dsp.vectorPhase)<<16)-desired)>>2);
    lossDelta=dsp.vectorLoss-(lossQ>>2);
  }
  HOT void run(unsigned first,unsigned second){
    x0=(first&~0x7ffffu)|GATE;
    y0=(second&0xf0000000u)|(x0&0x0fffffffu);
    appliedK=lastK=2;lossQ=127<<10;
    unsigned tail=0;
    next=tick()+1600;
    for(unsigned j=0;j<17280 && !err;++j){
      dsp.fade=j<7200?int(7200-j)*4:0;
      slot({0,0},j&7);
    }
    while(!err){
      slot(dsp.even(dsp.z[0]),0);
      const uint8_t *p=nullptr;
      if(loaded!=used){
        p=buf[used&(RING-1)]+8+pos*3;
        if(tail){gaps+=TAIL-tail;tail=0;}
      }else if(!tail)tail=TAIL;
      dsp.fade=tail && tail<900?int(900-tail)*36:0;
      dsp.load(p);
      slot(dsp.midpoint(),1);
      dsp.start();dsp.taps<0,3>();
      slot(dsp.even(dsp.z[1]),2);
      if(!tail && (pos==1 || pos==55) && (used&7)==0 && used)credit();
      dsp.taps<3,5>();
      slot(dsp.midpoint(),3);
      dsp.z[1]=odd<5>(dsp.b,hb2);
      slot(dsp.even(dsp.z[2]),4);
      dsp.taps<5,10>();
      slot(dsp.midpoint(),5);
      dsp.taps<10,15>();
      slot(dsp.even(dsp.z[3]),6);
      dsp.taps<15,19>();dsp.finish();
      slot(dsp.midpoint(),7);
      dsp.z[2]=dsp.b[5];dsp.z[3]=odd<5>(dsp.b,hb2);
      if(tail){
        if(!--tail){if(at)err=TRUNCATED;break;}
      }else{
        samples++;
        if(++pos==PAIRS){
          pos=0;++used;wr(0x60000914u,0x73);
        }
      }
    }
    for(unsigned i=0;i<4;++i)if(phasePeak[i]>worst)worst=phasePeak[i];
    while(!err&&int32_t(tick()-next)<0){}
    wr(T1,first&~GATE);wr(T2,second&~GATE);
  }
};
static Stream stream;
} // namespace isb
