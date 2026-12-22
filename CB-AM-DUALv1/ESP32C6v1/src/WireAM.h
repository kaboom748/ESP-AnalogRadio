// SPDX-License-Identifier: GPL-3.0-or-later
// PCM12 protocol for dual AM. One translation unit, polling UART0 on ESP32 Classic and ESP32-C6.
#pragma once
#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "hal/uart_ll.h"
#include "soc/uart_struct.h"
#include "soc/uart_reg.h"
#include "Platform.h"

namespace wire {
extern bool beginRx(uint64_t hz,int fine,const char* profile,bool raw);
extern void runRx();
extern bool runTx(uint64_t hz,unsigned apwr);
extern bool extraCommand(const char* line);
constexpr unsigned Errors=UART_RXFIFO_OVF_INT_RAW_M|UART_FRM_ERR_INT_RAW_M|UART_PARITY_ERR_INT_RAW_M;
static bool monoRequest;
static bool streaming,selected,rawMode;
static uint64_t tuned;
static int firstByte=-1;
static int fineHz;
static char mode[8]="HQ";
static inline uint32_t clocks(){return hw::tick();}
// Classic erratum CPU-3.21. Mask the FIFO transaction even during
// prefill and ASCII command parsing. Real-time callers are already masked.
static inline __attribute__((always_inline)) void readFifo(uint8_t* dst,unsigned n){
#if CONFIG_IDF_TARGET_ESP32
  const uint32_t saved=XTOS_SET_INTLEVEL(15);
#endif
  uart_ll_read_rxfifo(&UART0,dst,n);
#if CONFIG_IDF_TARGET_ESP32
  XTOS_RESTORE_INTLEVEL(saved);
#endif
}

static bool init(uint32_t baud){
  uart_config_t cfg={};
  cfg.baud_rate=baud;cfg.data_bits=UART_DATA_8_BITS;cfg.parity=UART_PARITY_DISABLE;
  cfg.stop_bits=UART_STOP_BITS_1;cfg.flow_ctrl=UART_HW_FLOWCTRL_DISABLE;
  cfg.source_clk=hw::uartClock;
  if(uart_param_config(UART_NUM_0,&cfg)!=ESP_OK ||
     uart_set_pin(UART_NUM_0,hw::txPin,hw::rxPin,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE)!=ESP_OK)return false;
  uart_ll_disable_intr_mask(&UART0,UINT32_MAX);
  uart_ll_rxfifo_rst(&UART0);uart_ll_clr_intsts_mask(&UART0,UINT32_MAX);
  streaming=baud==1500000;
  return true;
}
static void write(const void *data,unsigned size){
  auto p=static_cast<const uint8_t*>(data);
  while(size){
    unsigned n=uart_ll_get_txfifo_len(&UART0);
    // The original ESP32 TX count can lag AHB writes by several cycles.
    // Keep a hardware reserve, especially when returning a diagnostic block.
    if(n<=16)continue;
    n-=16;
    if(n>16)n=16;
    if(n>size)n=size;
    if(n){uart_ll_write_txfifo(&UART0,p,n);p+=n;size-=n;}
  }
}
static void flush(){while(!uart_ll_is_tx_idle(&UART0)){}}
static void text(const char* s){write(s,strlen(s));}
struct Receiver {
  uint8_t buf[2][400];
  unsigned bank,at,sent,index;
  bool fault;
};
static Receiver audio;
static inline bool IRAM_ATTR rxFrame(int l,int r,uint32_t level,bool lock,int carrierHz,bool stereo,unsigned marker,bool swapped){
  if(uart_ll_get_rxfifo_len(&UART0)){
    uint8_t ch;readFifo(&ch,1);
    firstByte=ch;return false;
  }
  if(audio.sent<400){
    unsigned n=400-audio.sent;
    if(n>4)n=4;
    if(uart_ll_get_txfifo_len(&UART0)>=n+8u){
      uart_ll_write_txfifo(&UART0,&audio.buf[audio.bank^1][audio.sent],n);
      audio.sent+=n;
    }
  }
  uint8_t *p=audio.buf[audio.bank];
  if(audio.at==0){
    unsigned v=audio.index;
    p[4]=v;p[5]=v>>8;p[6]=v>>16;p[7]=v>>24;
    if(level>32767)level=32767;
    p[8]=level;p[9]=(level>>8)|(lock?128:0);
    // PCMR trailer: signed residual Hz, little endian, then a lock tag.
    const uint32_t hz=lock?uint32_t(carrierHz):0;
    p[370]=hz;p[371]=hz>>8;p[372]=hz>>16;p[373]=hz>>24;
    p[374]=lock?'A':0;p[375]=lock?'D':0;
    p[376]=lock?'0':0;p[377]=lock?'1':0;
    p[378]=lock && stereo;p[379]=lock?(marker>255?255:marker):0;p[380]=lock && swapped;
  }
  unsigned a=(l>2047?2047:l< -2048?-2048:l)&4095;
  unsigned b=(r>2047?2047:r< -2048?-2048:r)&4095;
  p+=10+3*audio.at;
  p[0]=a;p[1]=(a>>8)|(b<<4);p[2]=b>>4;
  ++audio.index;
  if(++audio.at==120){
    if(audio.sent!=400){audio.fault=true;return false;}
    audio.bank^=1;audio.sent=audio.at=0;
  }
  return true;
}
static void resume(){
  selected=false;firstByte=-1;
  if(!beginRx(tuned,fineHz,mode,rawMode)){text("ERR AMRX\n");return;}
  memset(&audio,0,sizeof audio);audio.sent=400;
  for(auto &b:audio.buf)memcpy(b,"PCMR",4);
  char header[64];
  snprintf(header,sizeof header,"OK RX %llu 40000 %s\n",(unsigned long long)(tuned+fineHz),mode);
  text(header);flush();
  runRx();
  if(audio.sent && audio.sent<400)
    write(&audio.buf[audio.bank^1][audio.sent],400-audio.sent);
  flush();
  if(audio.fault || firstByte<0){text("ERR AMRX\n");return;}
  selected=true;
}

// The sender can fill the whole first grant, but cannot send past it until
// runTx() starts. This leaves time for the analog TX setup without UART loss.
constexpr unsigned Window=40,Slots=48,Tail=5400; // 150 ms after the last playable sample at 36 kHz
struct Transmit {
  unsigned loaded,played,rd,wr,at,pair,tail,gaps,error,granted;
  bool flow;
  char prefix[15];
  uint8_t credit[32];
  unsigned send,end,digit;
};
static Transmit ingress;
// A diagnostic RX record and TX buffering never coexist on this half-duplex radio.
union alignas(4) DuplexBuffer {
  uint8_t frames[Slots][362];
  int16_t samples[4096][2];
};
static DuplexBuffer buffer;
// Credits advance by eight frames and may be repeated unchanged. Keep
// the decimal representation for the timed loop, with no formatting calls.
static HOT void grant(){
  auto &t=ingress;
  const unsigned limit=t.played+Window;
  if(limit!=t.granted){
    unsigned k=30, carry=8;
    for(;;){
      unsigned v=unsigned(t.credit[k]-'0')+carry;
      if(v<10){t.credit[k]=uint8_t('0'+v);break;}
      t.credit[k]=uint8_t('0'+v-10);
      if(k==t.digit){
        t.credit[--t.digit]='1';
        #pragma GCC unroll 14
        for(unsigned j=0;j<14;j++)t.credit[t.digit-14+j]=t.prefix[j];
        break;
      }
      --k;carry=1;
    }
    t.granted=limit;
  }
  t.send=t.digit-14;t.end=32;
}
// Two receive opportunities per PCM pair. Three bytes each cover
// 216000 bytes/s versus the 150000 byte/s 8N1 line rate.
static HOT void receiveBytes(){
  auto &t=ingress;
  if(uart_ll_get_intraw_mask(&UART0)&Errors){t.error=1;return;}
  unsigned count=uart_ll_get_rxfifo_len(&UART0);
  while(count){
    if(t.loaded-t.played>=Slots || (t.flow && t.loaded>=t.granted)){t.error=4;return;}
    unsigned n=362-t.at;if(n>count)n=count;if(n>3)n=3;
    auto p=buffer.frames[t.wr];
    readFifo(p+t.at,n);
    t.at+=n;
    if(t.at==362){
      if(p[0]!='P'||p[1]!='C'||p[2]!='M'||p[3]!='T'){t.error=2;return;}
      unsigned idx=p[4]|(p[5]<<8)|(p[6]<<16)|(unsigned(p[7])<<24);
      if(idx!=t.loaded*108){t.error=3;return;}
      ++t.loaded;t.at=0;if(++t.wr==Slots)t.wr=0;
    }
    break;
  }
}
static FAST void sendBytes(){
  auto &t=ingress;
  if(t.send<t.end){
    unsigned n=t.end-t.send;if(n>2)n=2;
    if(uart_ll_get_txfifo_len(&UART0)>=n+8u){
      uart_ll_write_txfifo(&UART0,t.credit+t.send,n);t.send+=n;
    }
  }
}
static bool prime(bool flow){
  auto &t=ingress;
  memset(&t,0,sizeof t);t.flow=flow;
  static_assert(Window==40,"initial credit");
  memcpy(t.prefix,"OK PCM CREDIT ",15);
  memcpy(t.credit+15,t.prefix,14);
  t.digit=29;t.granted=Window;
  t.credit[29]='4';t.credit[30]='0';t.credit[31]='\n';
  uart_ll_clr_intsts_mask(&UART0,Errors);
  uint8_t zero[400]={},ready[4]={0xef,0xef,0xef,0xef};
  write(zero,400);write(ready,4);if(flow)grant();
  unsigned start=clocks(),last=start,retry=start;
  while(!t.error){
    unsigned was=t.at;receiveBytes();sendBytes();
    unsigned now=clocks();
    if(t.at!=was)last=now;
    if(t.loaded>=(flow?Window:16))return !t.error;
    if(t.loaded && !t.at && now-last>hw::cyclesPerMs*75)return !t.error;
    if(!t.loaded && !t.at && now-retry>hw::cyclesPerMs*70){
      if(flow)grant();
      retry=now;
    }
    if(now-start>hw::cyclesPerMs*1200){t.error=t.loaded||t.at?6:7;break;}
  }
  return false;
}
static inline bool IRAM_ATTR txDone(){return ingress.error || ingress.tail>=Tail;}
static inline const uint8_t* IRAM_ATTR next(){
  auto &t=ingress;
  sendBytes();
  if(t.error)return nullptr;
  if(t.loaded==t.played){
    if(++t.tail==Tail && t.at)t.error=6;
    return nullptr;
  }
  if(t.tail){t.gaps+=t.tail;t.tail=0;}
  // Redundant credit is a repeat of the same cumulative limit, not extra credit.
  if(t.flow && t.played && !(t.played&7) && (t.pair==1 || t.pair==55))grant();
  const uint8_t *p=buffer.frames[t.rd]+8+t.pair*3;
  if(++t.pair==108){
    t.pair=0;if(++t.rd==Slots)t.rd=0;
    ++t.played; // only valid contiguous PCMT data sustains continuous PTT
  }
  return p;
}
static void transmit(unsigned apwr,bool flow){
  selected=false;
  if(prime(flow) && !runTx(tuned,apwr) && !ingress.error)ingress.error=8;
  if(ingress.send<ingress.end)
    write(ingress.credit+ingress.send,ingress.end-ingress.send);
  if(ingress.error){
    uart_ll_rxfifo_rst(&UART0);uart_ll_clr_intsts_mask(&UART0,Errors);
    if(ingress.error!=7)text("ERR AMTX\n");
  }
  char report[96];
  snprintf(report,sizeof report,"OK PDM10_END n=%u u=%u f=%u\n",
           ingress.played*360,ingress.gaps,ingress.error);
  text(report);flush();resume();
}
static bool number(const char *s,unsigned limit,unsigned &v){
  v=0;if(!s||!*s)return false;
  while(*s){
    unsigned d=unsigned(*s++-'0');
    if(d>9 || d>limit || v>(limit-d)/10)return false;
    v=v*10+d;
  }
  return true;
}
static bool frequency(const char *p,uint64_t &hz){
  hz=0;if(!p||!*p)return false;
  for(;*p;++p){
    unsigned d=unsigned(*p-'0');
    if(d>9 || hz>(hw::maxHz-d)/10u)return false;
    hz=hz*10u+d;
  }
  if(hz>=1 && hz<=13)hz=(2407u+hz*5u)*1000000u+312500u;
  return hz>=hw::minHz && hz<=hw::maxHz;
}
static void command(char *line){
  if(!strcmp(line,"STOP")){selected=false;text("OK STOP\n");return;}
  if(!strcmp(line,"STATUS")){text("OK STATUS CB_AM_DUAL 1\n");return;}
  if(!strcmp(line,"CAPS")){text("OK CAPS PCM12\nOK PCM FLOW\nOK CAPS AMDUAL\n");return;}
  if(!strcmp(line,"CAPABILITIES?")){text("OK CAPABILITIES RX=2.4 TX=2.4\n");return;}
  if(extraCommand(line)){selected=false;return;}
  char *save=nullptr,*op=strtok_r(line," \t",&save);
  if(!op)return;
  auto token=[&](){return strtok_r(nullptr," \t",&save);};
  char *v=token();unsigned n;
  if(!strcmp(op,"RXPCM")||!strcmp(op,"IQTEST")){
    char *kind=token(),*f=token();
    if(!f)f=(char*)"0";
    bool neg=*f=='-';if(f&&(neg||*f=='+'))++f;
    unsigned correction;
    selected=false;
    if(!streaming){text("ERR BAUD\n");return;}
    uint64_t hz;
    if(!frequency(v,hz)||!kind||
       (strcmp(kind,"HQ")&&strcmp(kind,"ROBUST")&&strcmp(kind,"MONO"))||
       !number(f,50000,correction)||token()){text("ERR TUNE\n");return;}
    tuned=hz;fineHz=neg?-int(correction):int(correction);
    strcpy(mode,kind);rawMode=!strcmp(op,"IQTEST");resume();return;
  }
  const bool mono=!strcmp(op,"TXMONO");
  bool flow=mono||!strcmp(op,"TXFLOW");
  if(flow||!strcmp(op,"TXPCM")){
    if(!streaming || !selected || !number(v,191,n)||token()){text("ERR TX\n");return;}
    if(!mono && (tuned+24000u>hw::maxHz)){text("ERR TX\n");return;}
    monoRequest=mono;
    transmit(n,flow);
    monoRequest=false;return;
  }
  text("ERR COMMAND\n");
}
static void poll(){
  static char line[96];
  static unsigned count;
  static bool invalid;
  if(firstByte<0 && !uart_ll_get_rxfifo_len(&UART0)){delay(1);return;}
  while(firstByte>=0 || uart_ll_get_rxfifo_len(&UART0)){
    uint8_t v;
    if(firstByte>=0){v=uint8_t(firstByte);firstByte=-1;}
    else readFifo(&v,1);
    if(v=='\n'){
      if(invalid)text("ERR COMMAND\n");
      else if(count){line[count]=0;command(line);}
      count=0;invalid=false;
    }else if(v!='\r'){
      if((v<32 && v!='\t')||v>=127||count==sizeof(line)-1)invalid=true;
      else if(!invalid)line[count++]=char(v);
    }
  }
}
} // namespace wire
