// SPDX-License-Identifier: GPL-3.0-or-later
// Local V14 RadioText, HQ PCMR only. No audio, RF or AFC feedback path.
// The owning receiver is zeroed before begin(). All live state, including
// the format strings, must remain in high DRAM while Wemos E20 is armed.
#pragma once
#include <stdint.h>
#include <string.h>
namespace isb {
#define RT_HOT IRAM_ATTR __attribute__((noinline,optimize("Os")))
struct LocalRadioText {
  enum State { Search, Lost, Acquired, Measuring, Low, Medium, High, Stable };
  // A 35-character line plus the RadioText terminator takes nine groups.
  static constexpr unsigned Segments=9, Width=4*Segments, Cycle=12;
  static_assert(Cycle>=Segments+3 && Cycle<=2*Segments);
  char formats[8][Width+1],text[2][Width];
  uint16_t offsets[4],word;
  bool enabled,locked,announce;
  int fine,previous,wrap,sum,means[5],hz,rate;
  unsigned ticks,history,quiet,state;
  unsigned phase,negative,bit,block,crc,group,ab;
  unsigned cursor,style,magnitude,speed,different;
  int signHz,signRate;

  void begin(bool hq,int fineHz){
    enabled=hq;
    if(!hq)return;
    fine=fineHz;
    static constexpr char templates[][Width+1]={
      "AM  SEARCHING\r                      ",
      "AM  SYNC LOST\r                      ",
      "AM  SYNC ACQUIRED\r                  ",
      "AM    0.000kHz MEASURING\r           ",
      "AM    0.000kHz     0Hz/s LOW DRIFT\r ",
      "AM    0.000kHz     0Hz/s MED DRIFT\r ",
      "AM    0.000kHz     0Hz/s HIGH DRIFT\r",
      "AM    0.000kHz     0Hz/s STABLE\r    "
    };
    static_assert(sizeof(templates)==sizeof(formats));
    memcpy(formats,templates,sizeof(formats));
    memcpy(text[0],formats[Search],Width);
    offsets[0]=0xfc;offsets[1]=0x198;offsets[2]=0x168;offsets[3]=0x1b4;
  }

  // One signed, 1 s mean. Least-squares slope over five means with
  // weights -2,-1,0,1,2. Keep tenths through the threshold comparisons.
  RT_HOT void second(){
    ticks=0;
    hz=(sum+(sum<0?-2500:2500))/5000+fine;
    sum=0;
    means[0]=means[1];means[1]=means[2];means[2]=means[3];
    means[3]=means[4];means[4]=hz;
    if(history<5)++history;
    if(history<5){state=Measuring;return;}
    int slope=2*(hz-means[0])+means[3]-means[1];
    int a=slope<0?-slope:slope;
    rate=(slope+(slope<0?-5:5))/10;
    if(a<30){if(quiet<15)++quiet;}else quiet=0;
    if(a>1000 || (state==High && a>=850))state=High;
    else if(a>=200 || (state==Medium && a>=160))state=Medium;
    else if(quiet==15 || (state==Stable && a<40))state=Stable;
    else state=Low;
  }

  // Sample the held PLL rate at 5 kHz. An initial estimate is modulo
  // 40 kHz. Unwrap only adjacent estimates in the same lock interval.
  inline __attribute__((always_inline)) void observe(bool lock,int pilot){
    if(lock!=locked){
      announce=locked=lock;state=lock?Acquired:Lost;
      ticks=history=quiet=0;sum=wrap=rate=0;previous=pilot;
    }
    if(!lock)return;
    int d=pilot-previous;
    if(d>20000 && wrap>-320000)wrap-=40000;
    if(d< -20000 && wrap<320000)wrap+=40000;
    previous=pilot;
    sum+=pilot+wrap;
    if(++ticks==5000)second();
  }

  // Snapshot before the last repeated group. Build a separate message,
  // right to left, one character per tick. Never mix two measurements.
  inline __attribute__((always_inline)) void snapshot(){
    // Hold a new acquisition until the next snapshot, even if a 1 s
    // mean filled early. A short dropout is reported as reacquisition.
    style=announce?unsigned(Acquired):state;announce=false;cursor=Width;different=0;
    signHz=hz<0?'-':'+';
    magnitude=hz<0?-hz:hz;
    signRate=rate<0?'-':rate?'+':' ';
    speed=rate<0?-rate:rate;
    if(speed>9999)speed=9999; // signed display limit
  }
  RT_HOT void character(){
    unsigned k=--cursor;
    char ch=formats[style][k];
    if(style>=Measuring && k>=3 && k<=10 && k!=7){
      if(k>=6 || magnitude){
        unsigned q=magnitude/10;ch='0'+magnitude-q*10;magnitude=q;
      }else{ch=signHz;signHz=' ';}
    }
    if(style>=Low && k>=15 && k<=19){
      if(k==19 || speed){
        unsigned q=speed/10;ch='0'+speed-q*10;speed=q;
      }else{ch=signRate;signRate=' ';}
    }
    text[ab^1][k]=ch;
    different|=unsigned(ch!=text[ab][k]);
  }

  // 2A only, PI 0x4953. 9 segments followed by 3 repeated segments
  // give the V14 worker time to post a complete update (~1.051 s).
  // CRC and differential encoding are advanced one bit at a time.
  RT_HOT void symbol(){
    if(!bit){
      unsigned index=group<Segments?group:group-Segments;
      if(!block){
        if(group==Cycle-1)snapshot();
        word=0x4953;
      }else if(block==1)word=0x2000u|(ab<<4)|index;
      else{
        const char *p=text[ab]+4*index+2*(block-2);
        word=(unsigned(p[0])<<8)|p[1];
      }
      crc=0;
    }
    unsigned v=word>>15;
    negative^=v;
    word<<=1;
    if(bit<16){
      crc=((crc<<1)&1023u)^(((crc>>9)^v)?0x1b9u:0u); // x^10 + 0x1b9
      if(bit==15)word=(crc^offsets[block])<<6;
    }
    if(++bit==26){
      bit=0;
      if(++block==4){
        block=0;
        if(++group==Cycle){group=0;ab^=different;}
      }
    }
  }
  RT_HOT void update(uint8_t *p,bool lock,int pilot){
    observe(lock,pilot);
    if(cursor)character();
    if(phase<19)symbol();
    p[0]=(negative^(phase>=40))?uint8_t(-80):uint8_t(80);
    p[1]=0;
    phase+=19;
    if(phase>=80)phase-=80;
  }
  inline __attribute__((always_inline)) void put(uint8_t *frame,unsigned pair,bool lock,int pilot){
    // 120 PCMR pairs, 15 local IQ samples. Avoid the DSP servo slot.
    if((pair&7)==3 && enabled)update(frame+370+2*(pair>>3),lock,pilot);
  }
};
#undef RT_HOT
} // namespace isb
