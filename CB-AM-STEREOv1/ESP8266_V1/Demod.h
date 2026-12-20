// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "RxFilter.h"
#include "LiveBlend.h"
namespace isb {
// 40 kcomplex/s. The IF DC blocker is upstream of this mixer. Never remove
// baseband DC from the complex carrier before envelope and phase detection.
struct RxDSP {
  unsigned phase,inc,lock,level,n,carrier,limited;
  int16_t sn[1024],fir[27];
  int pilotHz;
  uint32_t track,anchor;
  bool mono,raw;
  LiveBlend blend;
  History<64> filter;
  int power,coarseI[17],coarseQ[17],best,bin,blockI,blockQ,sumI,sumQ;
  unsigned scan,age,hold,weak,found;
  int vi,vq,rate,drift,blockA,envelope,dcD,protect;
  int pilotI,pilotQ,detI,detQ,refI,refQ;
  int histI[20],histQ[20];
  unsigned cycles,confidence,loss;
  IQ lastGood;
  void init(bool m,bool r,bool robust){
    mono=m;raw=r;blend.init();inc=rxStep;
    memcpy(sn,sine,sizeof sn);memcpy(fir,robust?robustFir:rxFir,sizeof fir);
    power=100<<8;
  }
  static FAST int sat(int x,int k){return x>k?k:x< -k?-k:x;}
  static FAST int mag(int x,int y){
    int a=abs(x),b=abs(y);if(a<b){int t=a;a=b;b=t;}
    return a+((b*3)>>3);
  }
  static FAST int radius(int i,int q){
    int m=mag(i,q);if(m<1)return 0;
    int t=i*i+q*q;
    int a=(m+t/m+1)>>1;
    return (a+t/a+1)>>1;
  }
  static FAST int angle(int x,int y){
    // Signed turn in Q16. Approximate atan for the phase servo only.
    int a=abs(x),b=abs(y);
    if((a|b)==0)return 0;
    int t=((a>b?b:a)*2048)/(a>b?a:b);
    int f=(t*(8192+((2848*(2048-t))>>11)))>>11;
    if(b>a)f=16384-f;
    if(x<0)f=32768-f;
    return y<0?-f:f;
  }
  FAST void nextSpan(){
    if(++scan>=20)scan=0;
    int span=int(scan+1)>>1;
    track=anchor+uint32_t((scan&1)?-span:span)*214748365u;
    age=0;
  }
  // Twenty overlapping 2 kHz spans. Each correlator integrates for 8 ms.
  HOT void search(int i,int q){
    unsigned slot=age&7,group=age>>3;
    sumI+=i;sumQ+=q;++age;
    if(group){
      unsigned t=(group-1)*107374182u;
      for(int j=int(slot);j<17;j+=8){
        unsigned k=((j-8)*t)>>22;
        int c=sn[(k+256)&1023],s=sn[k];
        int x=coarseI[j]+((blockI*c+blockQ*s+4096)>>13);
        int y=coarseQ[j]+((blockQ*c-blockI*s+4096)>>13);
        if(group==40){
          int a=mag(x,y);if(a>best){best=a;bin=j-8;}x=y=0;
        }
        coarseI[j]=x;coarseQ[j]=y;
      }
    }
    if(slot!=7)return;
    blockI=(sumI+1)>>1;blockQ=(sumQ+1)>>1;
    sumI=sumQ=0;
    if(group!=40)return;
    if(best>320*5 && best>(power>>8)*145){
      anchor=track+uint32_t(bin)*13421773u;
      track=anchor;found=1;hold=weak=age=0;
      rate=drift=vi=vq=blockA=0;
    }else nextSpan();
    best=bin=0;
  }
  HOT void servo(){
    // 1 kHz phase observations. Start with a wide capture loop. Slew the
    // oscillator continuously, never step the phase during stereo audio.
    int a=vi,b=vq,env=blockA;
    vi=vq=blockA=0;
    int err=angle(a,b);
    if(!hold){phase+=unsigned(err)*65536u;err=0;}
    if(hold<1000)++hold;
    bool valid=env>120 && mag(a,b)>env/2 && (hold<25 || abs(err)<13600);
    if(!valid){
      if(++weak>=(carrier?32u:10u)){
        if(carrier){anchor+=unsigned(rate);track=anchor;scan=age=0;}
        else nextSpan();
        found=lock=carrier=cycles=confidence=loss=0;
        pilotI=pilotQ=detI=detQ=refI=refQ=0;
        return;
      }
    }else{
      if(weak)--weak;
      if(hold>=30)carrier=1;
      if(hold<52){
        rate=sat(rate+78*err,16106127);
        track=anchor+unsigned(rate+630*err);
      }else{
        // Type III loop estimates the relative oscillator slope. Slow
        // tracking avoids cancelling the 25 Hz difference-channel pilot.
        int e=sat(err,4400);
        drift=sat(drift+104*e,16000000);
        rate+=19*e+(drift>>8);
        track=anchor+unsigned(rate+308*e);
        if(abs(rate)>21474836){anchor+=unsigned(rate);rate=0;}
      }
      pilotHz=int32_t(anchor+unsigned(rate))/107374;
    }
  }
  FAST IQ lowpass(IQ u){
    IQ* v=filter.push(u);int x=v[26].i*fir[0]+8192,y=v[26].q*fir[0]+8192;
    #pragma GCC unroll 4
    for(int k=1;k<=26;k++){
      x+=(v[26-k].i+v[26+k].i)*fir[k];
      y+=(v[26-k].q+v[26+k].q)*fir[k];
    }
    return IQ{int16_t(x>>14),int16_t(y>>14)};
  }
  HOT void qualify(){
    unsigned j=cycles%20;
    int a=pilotI/800,b=pilotQ/800;pilotI=pilotQ=0;
    if(cycles>=20){detI-=histI[j];detQ-=histQ[j];}
    histI[j]=a;histQ[j]=b;detI+=a;detQ+=b;
    ++cycles;
    if(cycles<8)return;
    int count=cycles>=20?20:int(cycles);
    refI=detI/count;refQ=detQ/count;
    int amp=mag(refI,refQ);
    // Nominal pilot is 102 PCM units. Require repeated coherent evidence.
    if(amp>=(lock?29:43) && amp<=(lock?193:162)){
      loss=0;if(confidence<4)++confidence;
      if(confidence>=3)lock=1;
    }else{
      confidence=0;
      if(++loss>=7)lock=0;
    }
  }
  HOT void process(int i,int q,int &l,int &r){
    unsigned k=phase>>22;
    phase+=inc+track;n++;
    int c=sn[(k+256)&1023],s=sn[k];
    int x=(i*c+q*s+16384)>>15,y=(q*c-i*s+16384)>>15;
    int amp=mag(x,y);
    if(raw){l=x;r=y;level=amp;return;}
    int mean=power>>8;
    power+=(sat(amp,mean*5+32)*256-power)>>7;
    // E20 weighted I/Q is already at PCMR scale.
    level=mean;
    IQ u={int16_t(sat(x,8100)),int16_t(sat(y,8100))};
    if(amp>mean*5+120)u=lastGood;else lastGood=u;
    if(!found)search(u.i,u.q);
    else{
      vi+=u.i;vq+=u.q;blockA+=mag(u.i,u.q);
      if(++age==40){age=0;servo();}
    }
    // While searching, use the unfiltered magnitude: independent of phase.
    IQ f=lowpass(u);
    if(!carrier)f=u;
    int env=radius(f.i,f.q);
    if(!envelope)envelope=env*8192;
    int prev=envelope>>13;
    int speed=(!carrier || hold<60)?8:11;
    envelope+=(env*8192-envelope)>>speed;
    int base=prev<16?16:prev;
    int main=sat((env-prev)*2048/base,3600);
    int d=0;
    if(carrier && !mono){
      // Inverse C-QUAM: envelope * tan(phase). Keep deep fades bounded.
      int floor=env/4+1;
      int denom=f.i<floor?floor:f.i;
      int diff=env*int(f.q)/denom;
      d=sat(diff*2048/base,3000);
      dcD+=(d*4096-dcD)>>9;
      d-=dcD>>12;
      // Track 25 Hz on exact 1600-sample boundaries. Remove the vector
      // estimate before the audio matrix, without a notch in the sum.
      unsigned pos=n%1600;
      unsigned j=pos*16/25;
      int a=sn[j],b=sn[(j+256)&1023];
      if(hold>70){
        pilotI+=(d*a+8192)>>14;pilotQ+=(d*b+8192)>>14;
        if(pos==1599)qualify();
      }
      if(cycles>=8)d-=(sat(refI,170)*a+sat(refQ,170)*b+8192)>>14;
    }
    d=blend.side(d,lock&&!mono);
    l=main+d;r=main-d;
    int peak=abs(l)>abs(r)?abs(l):abs(r);
    if(peak>2047){
      ++limited;int need=4096-(2047*4096)/peak;
      if(need>protect)protect=need;
    }
    if(protect){
      l=(l*(4096-protect)+2048)>>12;r=(r*(4096-protect)+2048)>>12;
      protect-=(protect+511)>>9;
    }
  }
};
} // namespace isb

