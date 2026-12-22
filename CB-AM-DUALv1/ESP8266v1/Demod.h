// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "RxFilter.h"
#include "IqFix.h"
namespace isb {
// Receive at 48 kcomplex/s. The envelope FIR limits both lanes before
// this 5:6 converter. PCMR keeps 120 stereo pairs per 3 ms at 1.5 Mbaud.
struct ToPcm {
  int16_t h[5][8];
  History<8> hist;
  unsigned step;
  void init(){
    static const int16_t coeff[5][8]={
      {0,0,0,0,16384,0,0,0},
  {-61,344,-1165,3734,14905,-1735,433,-71},
  {-102,589,-2085,7934,11896,-2377,636,-107},
  {-107,636,-2377,11892,7938,-2085,589,-102},
  {-71,433,-1735,14901,3738,-1165,344,-61}
    };
    memcpy(h,coeff,sizeof h);
  }
  FAST bool output(int &l,int &r){
    const IQ *v=hist.push({int16_t(l),int16_t(r)});
    const unsigned k=step++;
    if(k==5){step=0;return false;}
    const int16_t *p=h[k];
    int a=8192,b=8192;
    #pragma GCC unroll 8
    for(unsigned j=0;j<8;++j){a+=p[j]*v[j].i;b+=p[j]*v[j].q;}
    l=a>>14;r=b>>14;
    return true;
  }
};

// 48 kcomplex/s. The IF DC blocker is upstream of this mixer. Never remove
// baseband DC from the complex carrier before taking its magnitude.
struct RxDSP {
  ImageFix fix;
  ToPcm pcm;
  unsigned phase,inc,lock,level,n,carrier,limited;
  int16_t sn[1024],fir[15];
  int carrierHz;
  uint32_t track,anchor;
  bool raw,forceMono,swapped,stereo;
  unsigned marker,tagPos,missed;
  int mix,route;
  struct Lane {
    int dc,reference,lo,bp;
    int bp2,lo2,ti,tq,gi,gq,pi,pq,ci,cq;
  };
  Lane left,right;
  History<64> filter;
  int power,coarseI[17],coarseQ[17],best,bin,blockI,blockQ,sumI,sumQ;
  unsigned scan,age,hold,weak,found,biasAge,settle;
  int vi,vq,rate,drift,phaseBias,blockA,protect;
  IQ lastGood;
  void init(bool r,bool robust){
    raw=r;inc=rxStep;pcm.init();
    for(int j=0;j<=192;++j)roots[j]=uint16_t(2048.0f*sqrtf(float(j+64))+.5f);
    memcpy(sn,sine,sizeof sn);memcpy(fir,robust?robustFir:rxFir,sizeof fir);
    power=100<<8;
  }
  static FAST int sat(int x,int k){return x>k?k:x< -k?-k:x;}
  static FAST int mag(int x,int y){
    int a=abs(x),b=abs(y);if(a<b){int t=a;a=b;b=t;}
    return a+((b*3)>>3);
  }
  // Normalize the squared radius to [2^28,2^30). Linear interpolation
  // of sqrt on [64,256] avoids four software divides per IQ sample.
  uint16_t roots[193];
  FAST int radius16(int i,int q){
    unsigned p=unsigned(i*i)+unsigned(q*q);
    if(!p)return 0;
    int shift=0;
    if(p>=(1u<<30)){p>>=2;shift=-1;}
    if(p<(1u<<14)){p<<=16;shift+=8;}
    if(p<(1u<<22)){p<<=8;shift+=4;}
    if(p<(1u<<26)){p<<=4;shift+=2;}
    if(p<(1u<<28)){p<<=2;++shift;}
    unsigned j=(p>>22)-64u,k=(p>>10)&4095u;
    unsigned a=roots[j],v=a*4096u+k*(roots[j+1]-a);
    return int((v+(1u<<(7+shift)))>>(8+shift));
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
    if(++scan>=24)scan=0;
    int span=int(scan+1)>>1;
    track=anchor+uint32_t((scan&1)?-span:span)*178956971u;
    age=0;
  }
  // 24 overlapping 2 kHz spans. Each correlator integrates for 8 ms.
  HOT void search(int i,int q){
    unsigned slot=age&7,group=age>>3;
    sumI+=i;sumQ+=q;++age;
    if(group){
      unsigned t=(group-1)*89478485u;
      for(int j=int(slot);j<17;j+=8){
        unsigned k=((j-8)*t)>>22;
        int c=sn[(k+256)&1023],s=sn[k];
        int x=coarseI[j]+((blockI*c+blockQ*s+4096)>>13);
        int y=coarseQ[j]+((blockQ*c-blockI*s+4096)>>13);
        if(group==48){
          int a=mag(x,y);if(a>best){best=a;bin=j-8;}x=y=0;
        }
        coarseI[j]=x;coarseQ[j]=y;
      }
    }
    if(slot!=7)return;
    blockI=(sumI+1)>>1;blockQ=(sumQ+1)>>1;
    sumI=sumQ=0;
    if(group!=48)return;
    if(best>384*5 && best>(power>>8)*174){
      anchor=track+uint32_t(bin)*11184811u;
      track=anchor;found=1;hold=weak=age=biasAge=settle=0;
      rate=drift=phaseBias=vi=vq=blockA=0;
    }else nextSpan();
    best=bin=0;
  }
  // Report residual RF frequency relative to dial + fine. The signed
  // 48 kHz phase interval wraps at +/-24 kHz. An initial lock on the
  // tagged carrier requires a half-turn offset to report the left one.
  FAST void reportCarrier(){
    int x=int32_t(anchor+unsigned(rate)+(swapped?0x80000000u:0u))>>1;
    carrierHz=(x+(x<0?-22370:22370))/44739;
  }
  HOT void servo(){
    // 1 kHz phase observations. Start with a wide capture loop. Slew the
    // oscillator continuously, keeping the channel filter centred as the LO drifts.
    int a=vi,b=vq,env=blockA;
    vi=vq=blockA=0;
    int err=angle(a,b);
    if(!hold){phase+=unsigned(err)*65536u;err=0;}
    if(hold<1000)++hold;
    if(hold==52)phaseBias=0; // also clear the seed after a lost observation
    bool valid=env>120 && mag(a,b)>env/2 && (hold<25 || abs(err)<13600);
    if(!valid){
      if(++weak>=(carrier?32u:10u)){
        if(carrier){anchor+=unsigned(rate);track=anchor;scan=age=0;}
        else nextSpan();
        found=lock=carrier=0;carrierHz=0;
        return;
      }
    }else{
      if(weak)--weak;
      if(hold>=30)lock=carrier=1;
      if(hold<52){
        // Reserve +/-400 Hz for the first 52 ms, including a fast
        // warm-up and the half-bin residual of the initial search.
        rate=sat(rate+65*err,35791394);
        track=anchor+unsigned(rate+525*err);
        // Estimate slope from the last 16 frequency corrections so the
        // tracking loop starts with the same oscillator velocity.
        if(hold>=36)phaseBias+=err;
        if(hold==51){
          drift=sat((phaseBias>>4)*(65*256),150000000);
          phaseBias=0;
        }
      }else{
        // Type III loop estimates the relative oscillator slope.
        int e=sat(err,4400);
        // settle 0..4 counts good windows, 5 selects narrow bandwidth.
        // Latch 6 until reacquisition to avoid toggling on difficult signals.
        // Average phase error over 40 ms to detect sustained drift.
        phaseBias+=e;
        if(++biasAge==40){
          biasAge=0;
          if(settle>=1 && (abs(phaseBias)>20000 || abs(drift)>11666667))settle=6;
          else if(settle<5)++settle;
          phaseBias=0;
        }
        // The wide loop follows rapid warm-up drift. The slope state
        // reaches about 6.55 kHz/s, with the rate integrator taking the rest.
        if(settle!=5){
          drift=sat(drift+185*e,150000000);
          rate+=33*e+(drift>>8);
          track=anchor+unsigned(rate+375*e);
        }else{
          // Narrow the loop to reduce phase jitter once stable.
          drift=sat(drift+11*e,150000000);
          rate+=4*e+(drift>>8);
          track=anchor+unsigned(rate+128*e);
        }
        if(abs(rate)>17895697){anchor+=unsigned(rate);rate=0;}
      }
      reportCarrier();
    }
  }
  FAST IQ lowpass(IQ u){
    IQ* v=filter.push(u);int x=v[14].i*fir[0]+8192,y=v[14].q*fir[0]+8192;
    #pragma GCC unroll 7
    for(int k=1;k<=13;k+=2){
      x+=(v[14-k].i+v[14+k].i)*fir[k];
      y+=(v[14-k].q+v[14+k].q)*fir[k];
    }
    return IQ{int16_t(x>>14),int16_t(y>>14)};
  }
  // The carriers are separated by Fs/2. A single complementary FIR
  // separates both AM envelopes with identical delay. Negating alternate
  // samples is needed only for the second carrier's coherence test.
  static FAST int detect(Lane &a,int env,bool fast){
    if(!a.dc)a.reference=a.dc=env*2048;
    int prev=(a.dc+1024)>>11;
    int speed=(fast||abs(a.dc-a.reference)>(a.reference>>3))?8:11;
    int half=1<<(speed-1);
    a.dc+=(env*2048-a.dc+half)>>speed;
    a.reference+=(a.dc-a.reference+half)>>speed;
    int base=(a.reference+1024)>>11;
    return sat((env-prev)*2048/(base<256?256:base),3600);
  }
  // Matched notches at 16 Hz on both audio paths. Q = 2, Q7 states,
  // 275 / 131072 = 2*sin(pi*16/48000) within 0.2 percent.
  static FAST int notch(Lane &a,int sample){
    int x=sample*128;
    a.lo+=(275*a.bp+65536)>>17;
    int reject=a.bp>>1;
    int hi=x-a.lo-reject;
    a.bp+=(275*hi+65536)>>17;
    return (x-reject+64)>>7;
  }
  static FAST void integrate(Lane &a,int x,int c,int s,int sign){
    // Reuse the audio notch rejection signal and cascade a second
    // 16 Hz bandpass in the detector only. Music keeps its full bass.
    a.lo2+=(275*a.bp2+65536)>>17;
    int reject=a.bp2>>1;
    int hi=x*128-a.lo2-reject;
    a.bp2+=(275*hi+65536)>>17;
    x=(reject+64)>>7;
    int i=(x*c+4096)>>13,q=(x*s+4096)>>13;
    a.ti+=i;a.tq+=q;
    a.gi+=sign*i;a.gq+=sign*q;
  }
  // Two complete cycles per 125 ms. Compare the coherent vector with a
  // half-window reversal (guard against other bass) and the previous
  // window (reject transient peaks or a drifting, unrelated bass note).
  static FAST int qualify(Lane &a){
    int t=mag(a.ti,a.tq);
    int e=mag(a.ti-a.pi,a.tq-a.pq);
    int g=mag(a.gi,a.gq);
    a.pi=a.ti;a.pq=a.tq;
    a.ti=a.tq=a.gi=a.gq=0;
    int strength=(t+6144)/12288;
    return g<t && e<t && strength>=14 && strength<=115 ? strength : 0;
  }
  HOT void decide(){
    const bool oldRoute=swapped;
    int a=qualify(left),b=qualify(right);
    // Require two narrow, coherent carriers and comparable DC levels.
    int x=mag(left.ci,left.cq),y=mag(right.ci,right.cq);
    left.ci=left.cq=right.ci=right.cq=0;
    bool valid=carrier && x>9000 && y>9000 && x<6*y && y<6*x &&
               x>(left.reference>>8) && y>(right.reference>>8);
    bool idA=valid && a>0 && a*2>b*3;
    bool idB=valid && b>0 && b*2>a*3;
    marker=idA?a:idB?b:0;
    if(marker){
      // The carrier loop may have acquired either side first.
      swapped=idA;missed=0;
      stereo=!forceMono;
    }else if(!carrier || !valid || ++missed>=2){
      stereo=false;
      // When only the tracked lane survives, route it directly to both
      // outputs. The missing complementary carrier cannot supply mono.
      if(!carrier || (x>9000 && (y<=9000 || 6*y<=x)))swapped=false;
    }
    // A PCMR frame can start on this very sample. Publish orientation
    // and frequency together, independently of the 1 ms servo phase.
    if(carrier && swapped!=oldRoute)reportCarrier();
  }
  HOT void process(int i,int q,int &l,int &r){
    if(!raw)fix.apply(i,q,inc+track,carrier,sn);
    unsigned k=phase>>22;
    phase+=inc+track;n++;
    int c=sn[(k+256)&1023],s=sn[k];
    int x=(i*c+q*s+16384)>>15,y=(q*c-i*s+16384)>>15;
    int amp=mag(x,y);
    if(raw){l=x;r=y;level=amp;return;}
    int mean=power>>8;
    power+=(sat(amp,mean*5+32)*256-power)>>7;
    level=mean;
    IQ u={int16_t(sat(x,8100)),int16_t(sat(y,8100))};
    if(amp>mean*5+120)u=lastGood;else lastGood=u;
    IQ f=lowpass(u);
    IQ mid=filter.ring[filter.pos+14];
    int bi=mid.i-f.i,bq=mid.q-f.q;
    if(!found)search(u.i,u.q);
    else{
      vi+=u.i;vq+=u.q;blockA+=mag(f.i,f.q);
      if(++age==48){age=0;servo();}
    }
    bool fast=!carrier||hold<60;
    int a=detect(left,radius16(f.i,f.q),fast);
    int b=detect(right,radius16(bi,bq),fast);
    int alt=(n&1)?-1:1;
    left.ci+=f.i;left.cq+=f.q;
    right.ci+=alt*bi;right.cq+=alt*bq;
    // 16 Hz matched reference. Reset after two periods to avoid drift.
    unsigned j=(tagPos*1431656u)>>22;
    int cc=sn[(j+256)&1023],ss=sn[j],sign=tagPos<3000?1:-1;
    // Hann weights reduce leakage from adjacent audio tones. Peak
    // coefficient is twice the mean, preserving modulation calibration.
    int win=16384-sn[(((tagPos*715828u)>>22)+256)&1023];
    cc=(cc*win)>>14;ss=(ss*win)>>14;
    integrate(left,(left.bp+128)>>8,cc,ss,sign);
    integrate(right,(right.bp+128)>>8,cc,ss,sign);
    if(++tagPos==6000){tagPos=0;decide();}
    if(!carrier){stereo=false;marker=0;swapped=false;}
    a=notch(left,a);b=notch(right,b);
    // Ramp both marker orientation and stereo width over 10.7 ms.
    int target=swapped?4096:0;
    if(route<target)route+=8;else if(route>target)route-=8;
    target=stereo && !forceMono?4096:0;
    if(mix<target)mix+=8;else if(mix>target)mix-=8;
    int z=((b-a)*route+2048)>>12;
    l=a+z;r=l+(((b-z-l)*mix+2048)>>12);
  }
  // Protect the encoded pair after fractional delay interpolation.
  FAST bool output(int &l,int &r){
    if(!pcm.output(l,r))return false;
    if(raw)return true;
    int peak=abs(l)>abs(r)?abs(l):abs(r);
    if(peak>2047){
      ++limited;int need=4096-(2047*4096)/peak;
      if(need>protect)protect=need;
    }
    if(protect){
      l=(l*(4096-protect)+2048)>>12;
      r=(r*(4096-protect)+2048)>>12;
      protect-=(protect+511)>>9;
    }
    return true;
  }
};
} // namespace isb
