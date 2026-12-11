#include "build_config.h"

#include <stdint.h>
#include "platform/platform.h"
#include "frontend_link.h"

#ifndef LIVE_USE_SDK_RF
#define LIVE_USE_SDK_RF 0
#endif
#if LIVE_USE_SDK_RF
extern "C" void yield();
extern "C" uint8_t rom_i2c_readReg(uint8_t, uint8_t, uint8_t);
#define IRAM_ATTR __attribute__((section(".iram.text")))
#define LIVE_REALTIME_ENTRY IRAM_ATTR __attribute__((noinline))
#else
#define IRAM_ATTR
#define LIVE_REALTIME_ENTRY
#endif

#ifndef LIVE_ENABLE_RX
#define LIVE_ENABLE_RX 1
#endif
#ifndef LIVE_RX_MPX3
#define LIVE_RX_MPX3 1
#endif
#ifndef LIVE_PCM_RX_FAST
#define LIVE_PCM_RX_FAST 1
#endif
#ifndef LIVE_RX_IQ_PROBE
#define LIVE_RX_IQ_PROBE 0
#endif
#ifndef LIVE_RX_IF_HZ
#define LIVE_RX_IF_HZ (LIVE_RX_WIDE_CAPTURE ? 12000u : 40739u)
#endif
namespace {
using LivePlatform::Clock;
constexpr uint32_t cpuHz=320000000u, baud=1500000u, mpxHz=120000u;
constexpr uint32_t UART_FIFO=0x60000000u, UART_STATUS=0x6000001cu;
constexpr uint32_t UART_INT_RAW=0x60000004u, UART_INT_CLR=0x60000010u;
constexpr uint32_t UART_CONF0=0x60000020u;
constexpr uint32_t UART_RX_OVERFLOW_RAW=1u<<4, UART_RX_FRAME_RAW=1u<<3, UART_RX_PARITY_RAW=1u<<2;
constexpr int32_t MpxQ4FullScale=2047*16;

inline __attribute__((always_inline)) uint32_t rd32(uint32_t address) {
  return *reinterpret_cast<volatile uint32_t*>(address);
}
inline __attribute__((always_inline)) void wr32(uint32_t address,uint32_t value) {
  *reinterpret_cast<volatile uint32_t*>(address)=value;
}
inline __attribute__((always_inline)) void memw() { asm volatile("memw" ::: "memory"); }
inline __attribute__((always_inline)) uint32_t counter() {
  uint32_t cycle;
  asm volatile("rsr.ccount %0":"=a"(cycle));
  return cycle;
}
inline __attribute__((always_inline)) uint8_t fifoCount() { return rd32(UART_STATUS)&255u; }
inline __attribute__((always_inline)) bool uartSend(uint8_t value) {
  if ((rd32(UART_STATUS)>>16&255u)>=120u) return false;
  wr32(UART_FIFO,value);
  return true;
}
inline __attribute__((always_inline)) void uartFlushRx() {
  const uint32_t old=rd32(UART_CONF0);
  wr32(UART_CONF0,old|(1u<<17));memw();
  wr32(UART_CONF0,old&~(1u<<17));
  wr32(UART_INT_CLR,0x1ffu);memw();
}
uint32_t head,tail,txPcmMissed,txPcmUnderruns,txPcmTailUnderruns,txPcmMinQueued;
#include "runtime/pcm_tx.h"
#if LIVE_ENABLE_RX
#include "runtime/iq_rx.h"
const Profile* rxProfile=&profiles[0];
Stats previousRx{};
Clock previousRxClock{};
#endif

Clock runningClock{};
uint32_t requestedCarrier=2442312500u;
int32_t receiveFine=0;
bool receiveSelected=false;

IRAM_ATTR void writeByte(uint8_t byte) {
  while (!uartSend(byte)) LivePlatform::feed();
}
IRAM_ATTR void text(const char* str) {
  while (*str) writeByte(uint8_t(*str++));
}
IRAM_ATTR void number(uint32_t n) {
  uint32_t power=1000000000u;
  bool started=false;
  for (unsigned digits=0;digits<10u;++digits) {
    uint8_t digit=0;
    while (n>=power) { n-=power;++digit; }
    if (started || digit || digits==9u) {
      writeByte(uint8_t('0'+digit));
      started=true;
    }
    if (digits<9u) power=pcmCreditPowers[digits+1u];
  }
}
LIVE_IRAM_SECTION("field") void field(const char* name,uint32_t value) { text(name);number(value); }

#include "frontend_tx.h"

#if LIVE_ENABLE_RX
#if LIVE_RX_IQ_PROBE
#include "runtime/iq_probe.h"
#endif
LIVE_REALTIME_ENTRY void listen() {
  const uint32_t rfHz=uint32_t(int64_t(requestedCarrier)+receiveFine);
  if (!LivePlatform::armRx(uint32_t(int64_t(rfHz)+LIVE_RX_IF_HZ))) {
    receiveSelected=false;
    text("ERR RX_RF\n");
    return;
  }
  if (LIVE_PCM_RX_FAST && !LivePlatform::boostRx320(runningClock)) {
    const bool restored=LivePlatform::stopRx(runningClock);
    // A command can arrive while RX is entering the fast clock. The platform
    // leaves it in the FIFO, so let the command loop handle it at 160 MHz.
    if (restored && (rd32(UART_STATUS)&255u)) return;
    receiveSelected=false;
    text("ERR RX_CLOCK\n");
    return;
  }
  previousRxClock=runningClock;
  text("OK RX ");number(rfHz);writeByte(' ');
  #if LIVE_RX_MPX3
  number(rxProfile->audioRate);
  #else
  number(pcmRxRate);
  #endif
  writeByte(' ');
  text(rxProfile->name);writeByte('\n');
  previousRx={};
  const uint32_t rateClock=runningClock.cpuKHz*1000u;
  runReceiver(*rxProfile,previousRx,rateClock);
  if (!LivePlatform::stopRx(runningClock)) {
    receiveSelected=false;
    text("ERR RX_CLOCK\n");
  }
}
#endif

LIVE_IRAM_SECTION("starts") bool starts(const char*& text,const char* prefix) {
  const char* end=text;
  while (*prefix) if (*end++!=*prefix++) return false;
  text=end;
  return true;
}
LIVE_IRAM_SECTION("decimal") uint32_t decimal(const char*& c) {
  uint32_t value=0;
  while (*c>='0'&&*c<='9') {
    const uint32_t digit=uint32_t(*c++-'0');
    if (value>429496729u||(value==429496729u&&digit>5u)) return UINT32_MAX;
    value=value*10u+digit;
  }
  return value;
}
void command(const char* c) {
  if (starts(c,"STATUS")&&!*c) { text("OK STATUS CB_FM_STEREO 4\n");return; }
  if (starts(c,"CAPABILITIES?")&&!*c) { text("OK CAPABILITIES RX=2.4 TX=2.4\n");return; }
  if (starts(c,"CAPS")&&!*c) {
    text("OK CAPS PCM12\nOK PCM FLOW\n");
    #if LIVE_ENABLE_RX && LIVE_RX_MPX3
    text("OK RX MPX3\n");
    #elif LIVE_ENABLE_RX
    text("OK RXBLEND 1\n");
    #endif
    return;
  }
  if (starts(c,"DIAG")&&!*c) {
    text("OK WEMOV2 FRONT\n");
    sessionDiagnostics(previousTx);
    #if LIVE_ENABLE_RX
    text("OK DIAG RX");
    field(" samples=",previousRx.samples);field(" captured=",previousRx.captured);
    field(" skipped=",previousRx.skipped);field(" timeouts=",previousRx.timeouts);
    field(" invalid=",previousRx.invalid);field(" sent=",previousRx.sent);
    field(" dropped=",previousRx.queueDrops);field(" late=",previousRx.maxLate);writeByte('\n');
    #if LIVE_RX_MPX3
    text("OK RXMPX DIAG");
    field(" cpu_khz=",previousRxClock.cpuKHz);field(" bus_khz=",previousRxClock.busKHz);
    field(" frames=",previousRx.sent/128u);
    #else
    text("OK RXPCM DIAG");
    field(" cpu_khz=",previousRxClock.cpuKHz);field(" bus_khz=",previousRxClock.busKHz);
    field(" pairs=",previousRx.pcmPairs);field(" frames=",previousRx.pcmFrames);
    field(" locked_frames=",previousRx.pcmLockedFrames);field(" dsp_peak=",previousRx.pcmDspPeak);
    #endif
    writeByte('\n');
    #endif
    return;
  }
  if (starts(c,"STOP")&&!*c) { receiveSelected=false;text("OK STOP\n");return; }
  #if LIVE_ENABLE_RX && LIVE_RX_IQ_PROBE
  if (starts(c,"RXIQ ")) {
    const uint32_t hz=decimal(c);
    if (*c++!=' ') { text("ERR RXIQ_ARGUMENT\n");return; }
    const uint32_t rate=decimal(c);
    if (*c++!=' ') { text("ERR RXIQ_ARGUMENT\n");return; }
    const uint32_t aperture=decimal(c);
    uint32_t action=0;
    if (*c==' ') { ++c; action=decimal(c); }
    if (*c || hz<2401000000u || hz>2482500000u || rate<30000u || rate>500000u ||
        aperture<16u || aperture>1024u || action>16u) { text("ERR RXIQ_ARGUMENT\n");return; }
    captureIqBlock(hz,rate,aperture,action);
    return;
  }
  #endif
  #if LIVE_ENABLE_RX && LIVE_RX_MPX3
  if (starts(c,"RX ")) {
  #else
  if (starts(c,"RXPCM ")) {
  #endif
    const uint32_t hz=decimal(c);
    if (hz<2401000000u||hz>2482500000u||*c++!=' ') { text("ERR FREQUENCY\n");return; }
    #if LIVE_ENABLE_RX
    const Profile* matched=nullptr;
    for (const auto& profile:profiles) {
      const char* end=c;
      if (starts(end,profile.name) && (!*end || *end==' ')) { matched=&profile;c=end;break; }
    }
    if (!matched) { text("ERR MODE\n");return; }
    rxProfile=matched;
    #if !LIVE_RX_MPX3
    pcmReceiver.setBlend(-1);
    #endif
    #else
    if (!starts(c,"HQ")) { text("ERR MODE\n");return; }
    #endif
    requestedCarrier=hz;
    receiveFine=0;
    if (*c==' ') {
      ++c;
      const bool neg=*c=='-';
      if (neg || *c=='+') ++c;
      const uint32_t fine=decimal(c);
      if (fine<=50000u) receiveFine=neg?-int32_t(fine):int32_t(fine);
    }
    receiveSelected=true;
    #if !LIVE_ENABLE_RX
    text("OK RX ");number(requestedCarrier+receiveFine);text(" 40000 HQ\n");
    #endif
    return;
  }
  if (starts(c,"PDM ")) {
    const uint32_t mode=decimal(c);
    if (*c || mode < 13u || mode > 18u) { text("ERR PDM\n");return; }
    requestedCellsPerSample=mode;
    text("OK PDM ");number(mode);writeByte('\n');return;
  }
  if (starts(c,"PACE ")) {
    if ((c[0]!='0' && c[0]!='1') || c[1]) { text("ERR PACE\n");return; }
    requestedPaced=c[0]=='1';
    text("OK PACE ");number(requestedPaced);writeByte('\n');return;
  }
  if (starts(c,"DAMP ")) {
    if ((c[0]!='0' && c[0]!='1') || c[1]) { text("ERR DAMP\n");return; }
    requestedDamped=c[0]=='1';
    text("OK DAMP ");number(requestedDamped);writeByte('\n');return;
  }
  const bool flow=starts(c,"TXFLOW ");
  if (flow||starts(c,"TXPCM ")) {
    const char* valueStart=c;
    const uint32_t power=decimal(c);
    if (*c||c==valueStart||power>191u) { text("ERR TX_APWR\n");return; }
    transmit(uint8_t(power),flow);
    return;
  }
  text("ERR COMMAND\n");
}
} // namespace

extern "C" [[noreturn]] void runLiveRadio() {
  if (!LivePlatform::boot160(runningClock)) {
#if LIVE_USE_SDK_RF
    text("ERR SDK_CLOCK");
    field(" cpu_khz=",runningClock.cpuKHz);field(" bus_khz=",runningClock.busKHz);
    field(" dport=",rd32(0x3ff00014u));field(" frc2=",rd32(0x60000628u));
    field(" pll1=",rom_i2c_readReg(103,4,1));field(" pll2=",rom_i2c_readReg(103,4,2));
    writeByte('\n');
#endif
    for (;;) LivePlatform::feed();
  }
  LivePlatform::setUartBaud(baud,runningClock);
  #if LIVE_ENABLE_RX
  prepareTables();
  #endif
  char line[48]{};
  unsigned length=0;
  bool invalid=false;
  for (;;) {
    LivePlatform::feed();
    uint8_t byte;
    #if LIVE_ENABLE_RX
    if (!pcmRxCommands.pop(byte) && !LivePlatform::readUart(byte)) {
    #else
    if (!LivePlatform::readUart(byte)) {
    #endif
      #if LIVE_ENABLE_RX
      if (receiveSelected && !length && !invalid) {
        listen();
        continue;
      }
      #endif
      #if LIVE_USE_SDK_RF
      yield();
      #endif
      continue;
    }
    if (byte=='\r') continue;
    if (byte=='\n') {
      line[length]='\0';
      if (length && !invalid) command(line);
      length=0;
      invalid=false;
    } else if (byte>=32u&&byte<=126u&&length+1u<sizeof(line)) {
      line[length++]=char(byte);
    } else {
      invalid=true;
    }
  }
}
