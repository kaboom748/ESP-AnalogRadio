// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>
namespace isb {
// Blind IQ image correction, before the first digital mixer. At 48 kIQ/s
// the two AM carriers are separated by exactly a half turn per sample.
// The supplied phase increment is the IF of either one, including the PLL.
struct ImageFix {
  uint32_t phi;
  unsigned pos;
  int acc[2][6]; // even / odd Hann sums at +IF, -IF and +3IF
  int re,im,priorR,priorI;
  bool pending;
  static FAST int cap(int v,int b){return v>b?b:v< -b?-b:v;}
  HOT void finish(bool cross){
    int a[2][6];
    unsigned peak=0;
    for(unsigned k=0;k<6;++k){
      int e=acc[0][k],o=acc[1][k];
      acc[0][k]=acc[1][k]=0;
      a[0][k]=e+o;a[1][k]=e-o;
      if(k<2)for(unsigned j=0;j<2;++j){
        int t=a[j][k];unsigned m=unsigned(t<0?-t:t);
        if(m>peak)peak=m;
      }
    }
    if(peak<262144u){pending=false;return;}
    unsigned shift=0;
    while(peak>4095u){peak>>=1;++shift;}
    for(unsigned j=0;j<2;++j)for(unsigned k=0;k<6;++k)
      a[j][k]=cap(a[j][k]>>shift,4096);
    int p=a[0][0]*a[0][0]+a[0][1]*a[0][1];
    int q=a[1][0]*a[1][0]+a[1][1]*a[1][1];
    const unsigned lane=q>p;
    const int *u=a[lane],*v=a[lane^unsigned(cross)];
    int x=u[2],y=u[3],power=lane?q:p;
    // A wanted AM tone can land exactly on the image. Its other
    // sideband lies at +3IF (same parity), mirrored about carrier v.
    // Subtract its conjugate rotated by twice v's phase before learning.
    int vp=v[0]*v[0]+v[1]*v[1];
    if(vp>(power>>6)){
      int den=(vp+1024)>>11;
      int c=(v[0]*v[0]-v[1]*v[1])/den,s=(2*v[0]*v[1])/den;
      x-=(c*u[4]+s*u[5]+1024)>>11;
      y-=(s*u[4]-c*u[5]+1024)>>11;
    }
    // Epsilon = corrected mirror / conjugate(carrier), in Q14.
    // Require two consistent windows and reject large outliers.
    int den=(power+8192)>>14;
    int r=(x*u[0]-y*u[1])/den,h=(x*u[1]+y*u[0])/den;
    if(r>700||r< -700||h>700||h< -700||r*r+h*h>490000){
      pending=false;return;
    }
    int dr=r-priorR,dh=h-priorI;
    if(pending && dr*dr+dh*dh<256*256){
      re+=(r+priorR-2*re+2)>>2;
      im+=(h+priorI-2*im+2)>>2;
    }
    pending=true;priorR=r;priorI=h;
  }
  FAST void apply(int &i,int &q,unsigned inc,bool locked,const int16_t *sn){
    unsigned phase=phi;
    phi+=inc;
    if(!locked){
      if(pos){
        for(unsigned j=0;j<6;++j)acc[0][j]=acc[1][j]=0;
        pos=0;
      }
      pending=false;return;
    }
    // Hann window, 2048 samples (42.67 ms). Products before summing
    // fit signed 32 bits even with saturated input and the Q4 window.
    int x=cap(i,16000),y=cap(q,16000);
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
      pos=0;
      // Fold 2*IF to the nearest carrier parity. Near zero beat the
      // carrier and its image cannot be distinguished. Freeze learning.
      unsigned d=(inc*2u+0x40000000u)&0x7fffffffu;
      if(d>0x3f000000u && d<0x41000000u){
        for(unsigned j=0;j<6;++j)acc[0][j]=acc[1][j]=0;
        pending=false;
      }else finish(((inc*2u+0x40000000u)>>31)!=0);
    }
    // y = z + epsilon*conj(z). Remove only that image, not a band
    // of programme audio. Keep the original gain and both sidebands.
    i-=(re*x+im*y+8192)>>14;
    q-=(im*x-re*y+8192)>>14;
  }
};
} // namespace isb
