#pragma once
#include "RxFilter.h"
#include "LiveBlend.h"
namespace isb {
// rxFir[0] is the centre coefficient. The I branch and H(Q) have
// exactly the same delay. All instance data live above the E20 aperture.
struct RxDSP {
  unsigned phase,inc,lock,level,n;
  int16_t sn[1024],h[128],fir[27];
  int pilotHz;
  uint32_t track;
  bool mono,raw;
  LiveBlend blend;
  History<512> delayLine;
  History<64> filter;
  IQ z[256],s1[128],s2[129],lastPilot,lastGood;
  int si[3],sq[3],dcI,dcQ;
  unsigned zz,age,hold,good,bad,base;
  int power,avgP,inv,agc,coarseI[17],coarseQ[17],best,bin;
  unsigned found,rejected;
  IQ aux[128];
  int ai,aq;
  // The audio path stays at the dial frequency while the detector searches.
  IQ mixed[128];
  uint16_t angle[256];
  unsigned turn;
  int sumI,sumQ,blockI,blockQ;
  int rotC,rotS;
  // ISB R7: successive 2 kHz search spans. Audio frequency does not
  // change until BOTH references have qualified a candidate.
  unsigned scan,weak,trial,coast,quietGain;
  uint32_t coastStep,coastPhase,anchor;
  int refLevel;
  unsigned limited;
  int reduction;
  int phaseI,phaseQ,relI,relQ;
  int maI,maQ,mbI,mbQ,mc,ms;
  IQ stageA[17],stageB[17],marker;
  unsigned mpos;
  FAST void nextSpan(){
    // The complex input is periodic at 40 kHz. Visit all 20 spans
    // starting at the last good rate. Unsigned phase arithmetic also
    // covers a drift through the signed +/-20 kHz representation seam.
    if(++scan==20)scan=0;
    int span=(scan+1)>>1;
    track=anchor+uint32_t((scan&1)?-span:span)*214748365u;
    age=0;
  }
  void init(bool m,bool r,bool robust){
    mono=m;raw=r;blend.init();
    inc=rxStep;memcpy(sn,sine,sizeof sn);memcpy(h,hilb,sizeof h);memcpy(fir,robust?robustFir:rxFir,sizeof fir);
    agc=4096;power=100<<8;rotC=16384;
  }
  static FAST int mag(int x,int y){
    int a=abs(x),b=abs(y);
    if(a<b){int t=a;a=b;b=t;}
    return a+(b*3>>3);
  }
  static FAST int sat(int x,int k){return x>k?k:x< -k?-k:x;}
  // 17-bin search centred on each span (+/-1000 Hz).
  // Accumulate 8 samples, then spread one block of 17 bins over 8 calls.
  // 40 blocks per 8 ms integration. Full-rate servo checks both references.
  HOT void search(int i,int q) {
    unsigned slot=age&7, group=age>>3;
    sumI+=i;sumQ+=q;age++;
    if(group){
      unsigned t=(group-1)*107374182u;
      for(int j=int(slot);j<17;j+=8){
        unsigned k=((j-8)*t)>>22;
        int c=sn[(k+256)&1023],s=sn[k];
        int x=coarseI[j]+((blockI*c+blockQ*s+4096)>>13);
        int y=coarseQ[j]+((blockQ*c-blockI*s+4096)>>13);
        if(group==40){
          int a=mag(x,y);
          if(a>best){best=a;bin=j-8;}
          x=y=0;
        }
        coarseI[j]=x;coarseQ[j]=y;
      }
    }
    if(slot!=7)return;
    blockI=(sumI+1)>>1;blockQ=(sumQ+1)>>1;
    sumI=sumQ=0;
    if(group==40){
      age=8;
      if(best>320*12 && best>int(power>>8)*28){
        track+=uint32_t(bin)*13421773u;found=1;hold=0;good=bad=weak=trial=0;
        relI=relQ=0;
      }else nextSpan();
      best=0;bin=0;
    }
  }
  // Three sliding averages at 40 kHz. The centre of the reference is
  // exactly 191 samples behind the input (128,128,129 taps).
  FAST IQ box(int j,IQ in,IQ &old){
    si[j]+=in.i-old.i;sq[j]+=in.q-old.q;old=in;
    return IQ{int16_t((si[j]+64)>>7),int16_t((sq[j]+64)>>7)};
  }
  // Filter the -17.5 kHz reference sparsely after the first 128 taps.
  // Two 17-tap stages at 5 kHz give a group delay of 191.5 input pairs.
  FAST void markerFilter(){
    IQ &a=stageA[mpos],&b=stageB[mpos];
    int i=(ai+64)>>7,q=(aq+64)>>7;
    maI+=i-a.i;maQ+=q-a.q;
    a=IQ{int16_t(i),int16_t(q)};
    i=(maI+8)>>4;q=(maQ+8)>>4;
    mbI+=i-b.i;mbQ+=q-b.q;
    b=IQ{int16_t(i),int16_t(q)};
    if(++mpos==17)mpos=0;
    marker=IQ{int16_t((mbI+8)>>4),int16_t((mbQ+8)>>4)};
  }
  FAST void servo(IQ p) {
    int m=mag(p.i,p.q),guard=mag(marker.i,marker.q);
    int cross=int(marker.q)*lastPilot.i-int(marker.i)*lastPilot.q;
    int e=int(marker.i)*marker.i+int(marker.q)*marker.q;
    lastPilot=marker;
    // A short bass transient can overwhelm the centre pilot. A coherent
    // marker keeps the clock going, but cannot acquire a station by itself.
    bool centre=m>=12 && m<guard*4 && guard<2*m && m*10>(power>>8);
    if(centre)weak=0;else if(weak<64)weak++;
    bool strong=guard>=8 && guard*10>(power>>8);
    if(!lock && trial<24)trial++;
    if(strong && (centre || (lock && weak<56)) && (lock || trial<24)){
      if(good<64)good++;
      bad=0;
      if(good>=5 && !lock){
        lock=1;coast=0;refLevel=guard<<8;
      }
      if(lock && !weak){
        // Independent marker is largely free of bass energy. Smooth it
        // for 0.2 s, and limit its effect during brief attenuations.
        int delta=(guard<<8)-refLevel;
        // Quick attack on a rising reference (a newly keyed station or
        // a hardware gain step). Keep the slow release on dips.
        if(delta>(refLevel>>2))refLevel+=sat(delta,refLevel)>>2;
        else refLevel+=sat(delta,refLevel>>1)>>7;
      }
      if(good>1){
        while(e>30000){e>>=1;cross>>=1;}
        int frac=sat((cross*1024)/(e+1),950);
        track+=uint32_t(frac*1350); // continuous modulo 2^32, no absolute AFC stop
        pilotHz=int32_t(track)/107374;
      }
    }else{
      good=0;
      if(++bad>=(lock?40u:9u) || (!lock && trial>=24)){
        if(lock){
          // Advance the same oscillator independently of the search
          // oscillator until a new pair of references has been confirmed.
          anchor=coastStep=track;
          coastPhase=uint32_t(angle[(n-191)&255])<<22;
          coast=10000;quietGain=20000;scan=0;
        }
        bool had=lock;lock=found=hold=age=bad=0;avgP=0;rejected++;
        if(!had)nextSpan();
        else track=anchor;
      }
    }
  }
  static FAST int radius(int i,int q){
    int m=mag(i,q);if(m<5)m=5;
    int a=(m+(i*i+q*q)/m+1)>>1;
    return a<5?5:a;
  }
  // Average centre phase relative to the independently tracked marker.
  // This removes bass from the phase estimate while preserving slow
  // differential drift between the sample clocks. Split expensive work.
  FAST void reference(IQ p){
    int a=radius(p.i,p.q);
    if(!avgP)avgP=a*256;
    avgP+=(a*256-avgP)>>6;
    int x=(p.i*mc+p.q*ms+8192)>>14;
    int y=(p.q*mc-p.i*ms+8192)>>14;
    int fade=lock?7:4;
    relI+=((x*256-relI)>>fade);relQ+=((y*256-relQ)>>fade);
  }
  FAST void normalMarker(){
    int a=radius(marker.i,marker.q);
    if(a<7)return;
    int scale=524288/a;
    mc=(marker.i*scale)>>5;ms=(marker.q*scale)>>5;
  }
  FAST void correct(){
    int x=relI>>8,y=relQ>>8;
    int r=radius(x,y);if(r<8)return;
    int scale=524288/r;
    x=(x*scale)>>5;y=(y*scale)>>5;
    phaseI=(mc*x-ms*y+8192)>>14;
    phaseQ=(mc*y+ms*x+8192)>>14;
  }
  FAST IQ follow(IQ u){
    unsigned back=(n-191)&255;
    IQ delayed=z[back];
    z[n&255]=u;
    // Only the detector uses the trial frequency. Keep the raw delayed
    // signal intact through candidate changes, lock and reacquisition.
    unsigned k=turn>>22;
    angle[n&255]=uint16_t(k);
    turn+=track;
    if(k){
      int c=sn[(k+256)&1023],s=sn[k];
      u=IQ{int16_t((u.i*c+u.q*s+8192)>>14),int16_t((u.q*c-u.i*s+8192)>>14)};
    }
    IQ v=box(0,u,mixed[n&127]);
    v=box(1,v,s1[n&127]);
    v=box(2,v,s2[zz]);if(++zz==129)zz=0;
    // At 40 kHz the marker is exactly -7/16 turns per sample.
    unsigned j=(448*n)&1023;
    int c0=sn[(j+256)&1023],s0=sn[j];
    IQ ref{int16_t((u.i*c0-u.q*s0+8192)>>14),int16_t((u.i*s0+u.q*c0+8192)>>14)};
    ai+=ref.i-aux[n&127].i;aq+=ref.q-aux[n&127].q;aux[n&127]=ref;
    if((n&7)==5)markerFilter();
    if(!found)search(ref.i,ref.q);
    else if(hold<430)hold++;
    else{
      if((n&63)==0)servo(v);
      if(found && !bad && (!coast || lock)){
        if((n&7)==6)normalMarker();
        if((n&7)==1 && !weak)reference(v);
        if((n&7)==2)correct();
      }
    }
    // Always advance the delayed NCO during a short marker dropout.
    // Absolute rotation speed is independent of the phase error servo.
    if(quietGain)quietGain--;
    if((lock || coast) && (abs(phaseI)+abs(phaseQ)>8192)){
      unsigned a=angle[back];
      if(!lock){
        a=coastPhase>>22;coastPhase+=coastStep;coast--;
      }
      int c=sn[(a+256)&1023],s=sn[a];
      rotC=(phaseI*c-phaseQ*s+8192)>>14;
      rotS=(phaseQ*c+phaseI*s+8192)>>14;
    }
    // Blanking uses the delayed sample and its time-aligned reference.
    int maxAmp=(avgP>>8)*6+50;
    if(lock && mag(delayed.i,delayed.q)>maxAmp){
      delayed.i=int16_t((int(z[(n-192)&255].i)+z[(n-190)&255].i)>>1);
      delayed.q=int16_t((int(z[(n-192)&255].q)+z[(n-190)&255].q)>>1);
    }
    int x=(delayed.i*rotC+delayed.q*rotS+8192)>>14;
    int y=(delayed.q*rotC-delayed.i*rotS+8192)>>14;
    return IQ{int16_t(sat(x,8100)),int16_t(sat(y,8100))};
  }
  FAST IQ lowpass(IQ u){
    IQ *v=filter.push(u);
    int x=8192+v[26].i*fir[0],y=8192+v[26].q*fir[0];
    #pragma GCC unroll 4
    for(int k=1;k<=26;k++){
      x+=(v[26-k].i+v[26+k].i)*fir[k];
      y+=(v[26-k].q+v[26+k].q)*fir[k];
    }
    return IQ{int16_t(x>>14),int16_t(y>>14)};
  }
  FAST void split(IQ u,int &l,int &r){
    dcI+=((int(u.i)*16384-dcI+128)>>8);
    dcQ+=((int(u.q)*16384-dcQ+128)>>8);
    u.i-=int16_t((dcI+8192)>>14);u.q-=int16_t((dcQ+8192)>>14);
    IQ *v=delayLine.push(u);
    int a=16384;
    #pragma GCC unroll 8
    for(int k=0;k<128;k++)
      a+=(v[256+2*k].q-v[254-2*k].q)*h[k];
    int x=v[255].i,y=mono?0:blend.side(a>>15,lock);
    // Keep the previous gain during the pilot-loss debounce. This lets
    // the loud samples still in the delay line leave at their old gain.
    if((n&31)==3 && (!lock || (!bad && !weak))){
      bool coherent=lock && !bad;
      // At TX, pilot/marker = 768/480. The two 17/16 filters
      // increase marker gain. The ratio is ~1.42 after filtering.
      int g=coherent?((refLevel*23+2048)>>12):(power>>8);
      int target=(coherent?565:680)*4096/(g<20?20:g);
      int cap=coherent?65536:32768;
      if(target>cap)target=cap;
      int change=(target-agc)>>(target+(target>>2)<agc?2:4);
      if(change>0){
        if(quietGain && !lock)change=0;
        else if(coherent || quietGain){
          // Slow gain release. Avoid turning a missing pilot into a loud burst.
          int rise=1+(agc>>9);
          if(change>rise)change=rise;
        }
      }
      agc+=change;
    }
    l=((x+y)*agc+4096)>>13;
    r=((x-y)*agc+4096)>>13;
    // Stereo-linked peak protection before PCM12 packing. Preserve the
    // L/R ratio and release over 12.8 ms. Report every overrange pair.
    int peak=abs(l)>abs(r)?abs(l):abs(r);
    if(peak>2047){
      ++limited;
      int need=4096-(2047*4096)/peak;
      if(need>reduction)reduction=need;
    }
    if(reduction){
      l=(l*(4096-reduction)+2048)>>12;
      r=(r*(4096-reduction)+2048)>>12;
      reduction-=(reduction+511)>>9;
    }
  }
  HOT void process(int i,int q,int &l,int &r){
    unsigned k=phase>>22;phase+=inc;n++;
    int c=sn[(k+256)&1023],s=sn[k];
    int a=(i*c+q*s+16384)>>15,b=(q*c-i*s+16384)>>15;
    int amp=mag(a,b);
    if(raw){l=a;r=b;level=amp;return;}
    int mean=power>>8;
    power+=(sat(amp,mean*5+32)*256-power)>>7;
    // E20 combines six weighted groups (sum of weights = 12).
    // The post-mixer magnitude is already in the PCMR range. Do not
    // multiply by the estimator scaling used on the C5.
    level=mean;
    IQ u={int16_t(sat(a,8100)),int16_t(sat(b,8100))};
    // Also suppress isolated RF impulses when the channel is quiet.
    if(amp>mean*4+90)u=lastGood;else lastGood=u;
    IQ synced=follow(u);
    split(lowpass(synced),l,r);

  }
};
} // namespace isb

