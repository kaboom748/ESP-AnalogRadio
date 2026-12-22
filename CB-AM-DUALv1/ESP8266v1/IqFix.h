// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>
namespace isb {
// 48 kIQ/s, 24 kHz separation. Spread the estimate over 18 sample
// periods to bound the ESP8266 E20 service time. All state is in RAM.
struct ImageFix {
  uint32_t phi;
  unsigned pos,peak,shift,lane;
  int acc[2][6]; // even / odd Hann sums at +IF, -IF and +3IF
  int re,im,priorR,priorI;
  int power,vp,xm,ym,cr,ci;
  bool pending,cross;
  static FAST int cap(int v,int b){return v>b?b:v< -b?-b:v;}
  // Estimate (1 << 28)/d, where d is the normalized denominator.
  // A linear seed followed by two Newton iterations needs no division.
  static FAST int inverse(int p,unsigned &s){
    s=0;
    if(p>=4194304){s+=8;p>>=8;}
    if(p>=262144){s+=4;p>>=4;}
    if(p>=65536){s+=2;p>>=2;}
    if(p>=32768){s+=1;p>>=1;}
    if(p>=16384){s+=1;p>>=1;}
    int r=46261-((30840*p)>>14);
    r=(r*(32768-((p*r)>>14)))>>14;
    return (r*(32768-((p*r)>>14)))>>14;
  }
  FAST void clear(){
    volatile int (*a)[6]=acc; // no library memset in the capture loop
    #pragma GCC unroll 6
    for(unsigned j=0;j<6;++j)a[0][j]=a[1][j]=0;
    peak=pos=0;
  }
  HOT __attribute__((optimize("no-jump-tables"))) void update(unsigned step){
    if(step<6){
      int e=acc[0][step],o=acc[1][step];
      acc[0][step]=e+o;acc[1][step]=e-o;
      if(step<2){
        unsigned t=unsigned(e<0?-e:e)+unsigned(o<0?-o:o);
        if(t>peak)peak=t;
      }
      return;
    }
    if(step==6){
      if(peak<262144u){pending=false;clear();return;}
      unsigned s=0,m=peak;
      if(m>=268435456u){m>>=16;s+=16;}
      if(m>=1048576u){m>>=8;s+=8;}
      if(m>=65536u){m>>=4;s+=4;}
      if(m>=16384u){m>>=2;s+=2;}
      if(m>=8192u){m>>=1;s+=1;}
      if(m>=4096u)++s;
      shift=s;return;
    }
    if(step<=12){
      unsigned k=step-7;
      acc[0][k]=cap(acc[0][k]>>shift,4096);
      acc[1][k]=cap(acc[1][k]>>shift,4096);
      return;
    }
    if(step==13){
      int p=acc[0][0]*acc[0][0]+acc[0][1]*acc[0][1];
      int q=acc[1][0]*acc[1][0]+acc[1][1]*acc[1][1];
      lane=q>p;power=lane?q:p;
      vp=(lane^unsigned(cross))?q:p;
      xm=acc[lane][2];ym=acc[lane][3];return;
    }
    if(step==14){
      // Rotate the opposite sideband by twice the source carrier
      // phase. Subtracting it prevents learning programme audio.
      cr=ci=0;
      if(vp>(power>>6)){
        const int *v=acc[lane^unsigned(cross)];
        unsigned s;
        int r=inverse(vp,s);
        cr=(((v[0]*v[0]-v[1]*v[1])>>s)*r)>>17;
        ci=(((2*v[0]*v[1])>>s)*r)>>17;
      }
      return;
    }
    const int *u=acc[lane];
    if(step==15){
      xm-=(cr*u[4]+ci*u[5]+1024)>>11;
      ym-=(ci*u[4]-cr*u[5]+1024)>>11;
      return;
    }
    if(step==16){
      unsigned s;
      int r=inverse(power,s);
      cr=(cap((xm*u[0]-ym*u[1])>>s,8192)*r)>>14;
      ci=(cap((xm*u[1]+ym*u[0])>>s,8192)*r)>>14;
      return;
    }
    // Reject transients and require two consistent estimates.
    if(cr*cr+ci*ci<=490000){
      int dr=cr-priorR,dh=ci-priorI;
      if(pending && dr*dr+dh*dh<256*256){
        re+=(cr+priorR-2*re+2)>>2;
        im+=(ci+priorI-2*im+2)>>2;
      }
      pending=true;priorR=cr;priorI=ci;
    }else pending=false;
    clear();
  }
  FAST void apply(int &i,int &q,unsigned inc,bool locked,const int16_t *sn){
    unsigned phase=phi;
    phi+=inc;
    if(!locked){
      if(pos)clear();
      pending=false;return;
    }
    int x=cap(i,16000),y=cap(q,16000);
    if(pos<2048){
      unsigned k=phase>>22,t=(phase*3u)>>22;
      int c=sn[(k+256)&1023],s=sn[k];
      int a=sn[(t+256)&1023],b=sn[t];
      int w=(16896-sn[((pos>>1)+256)&1023])>>10;
      int *v=acc[pos&1];
      v[0]+=((x*c+y*s+8192)>>14)*w;
      v[1]+=((y*c-x*s+8192)>>14)*w;
      v[2]+=((x*c-y*s+8192)>>14)*w;
      v[3]+=((y*c+x*s+8192)>>14)*w;
      v[4]+=((x*a+y*b+8192)>>14)*w;
      v[5]+=((y*a-x*b+8192)>>14)*w;
      if(++pos==2048){
        unsigned d=inc*2u+0x40000000u;
        cross=(d>>31)!=0;
        d&=0x7fffffffu;
        if(d>0x3f000000u && d<0x41000000u){clear();pending=false;}
      }
    }else{
      unsigned step=pos++-2048;
      update(step);
    }
    i-=(re*x+im*y+8192)>>14;
    q-=(im*x-re*y+8192)>>14;
  }
};
} // namespace isb
