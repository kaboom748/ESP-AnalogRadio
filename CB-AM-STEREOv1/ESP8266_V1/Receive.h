#pragma once
#include "Radio.h"
#include "Demod.h"
#include "LocalRadioText.h"
#include <new>
namespace isb {
constexpr uint32_t E20=0x3ff20e20,E24=E20+4,E4C=0x3ff20e4c;
constexpr uint32_t ARM=1u<<31,TR=1u<<19,FIN=1u<<18;
constexpr unsigned STRIDE=25, GROUPS=6, WORDS=4*STRIDE*GROUPS;
static volatile uint32_t rxCapture[WORDS+48] __attribute__((section(".data"),used,aligned(4)))={0x49515258};
struct RxStats { uint32_t cnt, peak, late, fault, cost, lag, clips, drop, level, locks, freq, changes, gain, inputPeak, minimum, maximum, limited; };
static RxStats logRx;
static int rxFirst=-1,requestedWidth=-1;
static unsigned commandsOk,commandsBad;
static FAST int signed10(uint32_t x){return int((x&1023u)^512u)-512;}
// During E20 acquisition the lower 32 KiB of DRAM cannot be accessed.
// All live RX data and DSP tables sit in the high portion of the TX ring.
struct AmReceiver {
  RxStats st;
  RxDSP ds;
  LocalRadioText radioText;
  uint8_t frames[2][400];
  unsigned idx,output,pair;
  int first;
  // V16 receiver. Start on the middle RF row, with two lower RF steps
  // available for strong nearby AM carriers. Adjust only while E20 is idle.
  unsigned peak,hot,weakCount,coarse;
  uint16_t scale[6];
  FAST void observe(unsigned a,unsigned b){
    if(ds.raw)return;
    unsigned x=unsigned(abs(signed10(a))),y=unsigned(abs(signed10(b>>10)));
    unsigned high=x>y?x:y;
    if(high>peak)peak=high;
    if(high>st.inputPeak)st.inputPeak=high;
    if(high>=248)++hot;
    if(st.cnt&511u)return;
    unsigned g=st.gain;
    unsigned rf=coarse;
    if(hot>=4){
      weakCount=0;
      if(g)--g;
      else if(rf){--rf;}
    }
    else if(peak<62 && !g && rf<2){
      if(++weakCount>=(ds.carrier?14u:6u)){++rf;weakCount=0;}
    }
    else if(peak<88 && g<5){
      if(++weakCount>=(ds.carrier?8u:3u)){++g;weakCount=0;}
    }else weakCount=0;
    peak=hot=0;
    if(rf!=coarse){
      unsigned word=rf==0?0:rf==1?0x40:0x60;
      if(!pbput(3,1,word)){st.fault=10;return;}
      coarse=rf;++st.changes;
    }
    if(g==st.gain)return;
    if(!pbput(3,2,6u|(g<<3))){st.fault=10;return;}
    st.gain=g;++st.changes;
  }
  void init(bool mono,bool raw,bool robust,int fineHz){
    memset(this,0,sizeof(*this));
    first=-1;output=400;
    for(auto &f:frames)memcpy(f,"PCMR",4);
    st.gain=2;coarse=2;st.minimum=32767;
    // Nominal inverse step (about 2 dB) yields a relative meter, not dBm.
    // The largest scale is 1.5. Max |I|, |Q| <= 12 * 1023 after mixing.
    unsigned factor=1536;
    for(unsigned k=0;k<6;k++){scale[k]=factor;factor=(factor*813+512)>>10;}
    radioText.begin(!mono && !raw && !robust,fineHz);
    ds.init(mono,raw,robust);ds.blend.init(requestedWidth);
  }
  FAST int bound(int a){
    if(a>2047||a< -2048){st.clips++;return a>0?2047:-2048;}
    return a;
  }
  FAST void frame(int i,int q){
    unsigned s=rd(UST);
    if((s&255) && first<0){
      unsigned ch=rd(FIFO)&255;
      if(!ds.blend.consume(ch,st.cnt))first=int(ch);
    }
    if(output<400 && ((s>>16)&255)<118){
      const uint8_t *b=frames[idx^1];
      for(unsigned j=0;j<4 && output<400;j++)wr(FIFO,b[output++]);
    }
    int l,r;ds.process(i,q,l,r);
    uint8_t *b=frames[idx];
    if(pair==0){
      uint32_t x=st.cnt;
      b[4]=x;b[5]=x>>8;b[6]=x>>16;b[7]=x>>24;
      unsigned m=ds.raw?ds.level:((ds.level*scale[st.gain]+512u)>>10);
      if(m>30000)m=30000;
      if(st.cnt>=1200){
        if(m<st.minimum)st.minimum=m;
        if(m>st.maximum)st.maximum=m;
      }
      b[8]=m;b[9]=(m>>8)|((ds.lock&&!ds.mono)?128:0);
      st.locks+=ds.lock;st.level=m;if(ds.carrier)st.freq=ds.pilotHz;
    }
    unsigned a=bound(l)&4095,z=bound(r)&4095;
    uint8_t *p=b+10+pair*3;
    p[0]=a;p[1]=(a>>8)|(z<<4);p[2]=z>>4;
    radioText.put(b,pair,ds.carrier,ds.pilotHz);
    st.cnt++;
    if(++pair==120){
      if(output<400){st.drop++;st.fault=4;return;}
      pair=0;output=0;idx^=1;
      wr(0x60000914u,0x73);
    }
  }
  HOT void run(){
    const uint32_t cfg=(WORDS+1)|0x8000;
    uint32_t target=tick()+1600;
    int i=0,q=0;
    while(first<0 && !st.fault){
      wr(E20,cfg);wr(E20,cfg|ARM);
      uint32_t now;
      while(int32_t((now=tick())-target)<0){}
      wr(E20,cfg|ARM|TR);wr(E20,cfg|ARM);
      unsigned late=now-target;target+=4000;
      if(late>st.peak)st.peak=late;
      if(late>=32)st.late++;
      frame(i,q);
      unsigned cost=tick()-now;
      if(cost>st.cost)st.cost=cost;
      while(!(rd(E20)&FIN)){
        if(tick()-now>5200){wr(E20,0);st.fault=1;return;}
      }
      uint32_t status=rd(E24);wr(E20,cfg);
      if((rd(E20)&ARM) || status!=(((WORDS+1)<<16)|WORDS)){st.fault=2;break;}
      if(late>4000){st.fault=3;break;}
      i=q=0;
      #pragma GCC unroll 6
      for(unsigned g=0;g<GROUPS;g++){
        const volatile uint32_t *v=rxCapture+4*g*STRIDE;
        uint32_t u=v[0],b=v[STRIDE],d=v[2*STRIDE],e=v[3*STRIDE];
        int w=g==0||g==5?1:g==1||g==4?2:3;
        i+=w*(signed10(u)-signed10(d)+signed10(e>>10)-signed10(b>>10));
        q+=w*(signed10(d>>10)-signed10(u>>10)+signed10(e)-signed10(b));
      }
      // Observe two raw 10-bit components, independent of audio gain.
      observe(rxCapture[0],rxCapture[STRIDE]);
      unsigned elapsed=tick()-now;
      if(elapsed>st.lag)st.lag=elapsed;
    }
    // Complete any PCMR already crossing the UART before sending control replies.
    uint32_t end=tick()+CYC_MS*5;
    while(output<400 && int32_t(tick()-end)<0){
      if(((rd(UST)>>16)&255)<120)wr(FIFO,frames[idx^1][output++]);
    }
  }
};
constexpr unsigned OFFSET=28*LEN;
static_assert(OFFSET+sizeof(AmReceiver)<=sizeof buf);
static_assert(OFFSET%alignof(AmReceiver)==0);
static bool receiveStart(unsigned hz,const char *kind,bool raw,int fineHz){
  uint32_t stack=0;
  auto mem=reinterpret_cast<uint8_t*>(buf)+OFFSET;
  if(!safeBoard || uint32_t(rxCapture)!=0x3ffe8000u || uint32_t(mem)<0x3fff0000u ||
     uint32_t(&stack)<0x3fff0000u || !quiet()){logRx.fault=5;return false;}
  ioBad=0;
  for(unsigned k=0;k<48;k++)rxCapture[WORDS+k]=0xf6ac0000+k;
  bool ok=tune(hz,true);
  AmReceiver *r=new(mem) AmReceiver;
  r->init(!strcmp(kind,"MONO"),raw,!strcmp(kind,"ROBUST"),fineHz);
  if(ok){
    // Build the reply before disabling IRQs. Only advertise RX when the
    // FIFO is exclusively ours, including V14's immediate BLEND 100.
    char ack[64];int bytes=snprintf(ack,sizeof ack,"OK RX %u 40000 %s\n",hz,kind);
    Serial.flush();
    while(r->first<0 && Serial.available()){
      int v=Serial.read();if(v>=0 && !r->ds.blend.consume(v,0))r->first=v;
    }
    ESP.wdtFeed(); ESP.wdtDisable();
    uint32_t ps=xt_rsil(15),mac=rd(MAC),rx=rd(RX),p=rd(PC),ctrl=rd(E20),l=rd(E4C);
    wr(MAC,0);wr(RX,rx|(1u<<27));wr(PC,p|1);
    unsigned a=pbget(2,1),b=pbget(3,1),f=pbget(3,2);
    ok=pbput(2,1,0x1c6)&&pbput(3,1,0x60)&&pbput(3,2,6u|(r->st.gain<<3))&&
       pbget(2,1)==0x1c6&&pbget(3,1)==0x60&&pbget(3,2)==(6u|(r->st.gain<<3));
    wr(E4C,0x03020100);
    if(ok){
      for(int j=0;j<bytes;j++)wr(FIFO,uint8_t(ack[j]));
      r->run();
    }
    wr(E20,ctrl&~(ARM|TR|FIN));wr(E4C,l);
    bool restored=pbput(2,1,a);restored=pbput(3,1,b)&&restored;restored=pbput(3,2,f)&&restored;
    restored=restored&&pbget(2,1)==a&&pbget(3,1)==b&&pbget(3,2)==f&&rd(E4C)==l&&!(rd(E20)&ARM);
    wr(RX,rx);wr(PC,p&~2u);wr(MAC,mac);
    xt_wsr_ps(ps);ESP.wdtEnable(0);ESP.wdtFeed();
    if(!restored){safeBoard=false;r->st.fault=6;}
  }
  rxFirst=r->first;
  requestedWidth=r->ds.blend.request;
  commandsOk=r->ds.blend.accepted;commandsBad=r->ds.blend.rejected;
  r->st.limited=r->ds.limited;
  logRx=r->st;r->~AmReceiver();
  if(!ok)logRx.fault=7;
  wifi_set_opmode_current(NULL_MODE);delay(25);
  for(unsigned k=0;k<48;k++)if(rxCapture[WORDS+k]!=0xf6ac0000+k)logRx.fault=8;
  if(wifi_get_opmode()!=NULL_MODE || !quiet())logRx.fault=9;
  if(logRx.fault>=8)safeBoard=false;
  return logRx.fault==0;
}
static void rxInfo(){
  auto &s=logRx;
  Serial.printf("OK AM RX n=%u peak=%u late=%u fault=%u cpu=%u cycles=%u drop=%u\n",s.cnt,s.peak,s.late,s.fault,s.cost,s.lag,s.drop);
  Serial.printf("OK AM LEVEL m=%u lock=%u freq=%d clips=%u\n",s.level,s.locks,int(s.freq),s.clips);
}
} // namespace isb

