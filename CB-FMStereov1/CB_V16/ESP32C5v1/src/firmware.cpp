/* SPDX-License-Identifier: GPL-3.0-or-later
 * CB FM stereo PCM12 and V13 wire compatibility for ESP32-C5.
 * Upstream: kaboom748/ESP-AnalogRadio, commit8470a9f7dcd2846648696e850763509127bd3541.
 * Original firmware contains SP8ESA's MIT notice, retained in NOTICE.
 */
#include <Arduino.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "driver/uart.h"
#include "hal/uart_ll.h"
#include "soc/uart_struct.h"
#include "soc/uart_reg.h"
#include "esp_timer.h"
#include "c5_radio.h"
#include "c5_rx.h"
#include "c5_tx.h"
#include "c5_tx_radio.h"
#include "c5_bands.h"
#include "pcm12_wire.h"
#include "c5_pcm_tx_dsp.h"
#ifndef CB13_BENCH_GAIN
#define CB13_BENCH_GAIN 0
#endif

namespace {
constexpr uint32_t CpuHz=240000000,Baud=1500000,StartLevel=4096;
constexpr uint32_t InputTimeoutMs=150,ArmTimeoutMs=1200;
constexpr unsigned Payload=128,Header=10,Frame=138,RxSlots=8;
constexpr uint32_t PcmDspBudget=370;
constexpr uint32_t PcmUartBudget=180;
constexpr uint32_t PcmCreditBudget=520;
constexpr uint32_t UartErrors=UART_RXFIFO_OVF_INT_RAW_M|UART_FRM_ERR_INT_RAW_M|UART_PARITY_ERR_INT_RAW_M;
const char *const ProfileNames[]={"HQ","ROBUST","MONO"};
const uint32_t ProfileRates[]={120000,96000,48000};
uint64_t frequency=UINT64_C(2442312500);
int32_t fine=0;
unsigned profile=0;
uint8_t apwr=63;
bool receiveRequested=false,receiving=false,transmitting=false;
bool pcmRx=false,pcmTx=false;
const char *lastTxMod="NONE";
// A complete control line may span any number of RX pump calls. Only normal
// commands leave the capture loop. Live BLEND lines never interrupt PCMR.
enum class ControlEvent : uint8_t { More, Line, QuickTx };
struct ControlInput {
    char text[48] = {};
    unsigned length = 0;
    bool invalid = false;
    uint32_t lastByte = 0;

    void IRAM_ATTR clear() {
        length = 0;
        invalid = false;
    }
    bool IRAM_ATTR partial() const { return length || invalid; }
    void IRAM_ATTR expire(uint32_t now) {
        if (partial() && now - lastByte >= (CpuHz / 1000u) * 120u) clear();
    }
    ControlEvent IRAM_ATTR push(uint8_t byte, uint32_t now) {
        lastByte = now;
        if (byte == 0xa5 && !partial()) return ControlEvent::QuickTx;
        if (byte == '\n') {
            text[length] = 0;
            return ControlEvent::Line;
        }
        if (byte != '\r') {
            if (((byte >= 32 && byte <= 126) || byte == '\t') && length < sizeof(text) - 1)
                text[length++] = (char)byte;
            else invalid = true;
        }
        return ControlEvent::More;
    }

    // Parse the live command with bounded work in IRAM. A bad percentage is
    // consumed without changing the last value or injecting text into PCMR.
    bool IRAM_ATTR applyLiveBlend() const {
        if (length < 5 || text[0] != 'B' || text[1] != 'L' || text[2] != 'E' ||
            text[3] != 'N' || text[4] != 'D') return false;
        const char *p = text + 5;
        if (*p && *p != ' ' && *p != '\t') return false;
        if (invalid) return true;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p < '0' || *p > '9') return true;
        int percent = 0;
        do {
            percent = percent * 10 + (*p++ - '0');
            if (percent > 100) return true;
        } while (*p >= '0' && *p <= '9');
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) c5_rx_pcm_set_blend(percent);
        return true;
    }
};
ControlInput control;
ControlEvent pendingControl = ControlEvent::More;
DRAM_ATTR uint8_t rxQueue[RxSlots][pcm12::RxFrameSize];
uint16_t rxRead=0,rxWrite=0,rxFill=0,rxSend=0;
uint32_t rxUartDeadline=0;
struct WireStats {uint32_t bytes=0,frames=0,drops=0,maxQueue=0,maxFifo=0;};
WireStats wire,lastWire;
c5_rx_stats_t lastRx={};
c5_tx_stats_t lastTx={};
struct TxStats {uint32_t received=0,accepted=0,dropped=0,overflow=0,frame=0,parity=0,reserved=0;};
TxStats tx,lastTxWire;
bool txReceived=false;
uint32_t txLastCycles=0,txWatch=0;
uint64_t txArmedAt=0,txLastReady=0;
DRAM_ATTR pcm12::Ingress pcmIngress;
uint32_t pcmMaxRender=0;
uint32_t pcmMaxHotRender=0;

inline uint32_t IRAM_ATTR cycles() {uint32_t c;asm volatile("rdcycle %0":"=r"(c));return c;}
inline bool before(uint32_t a,uint32_t b) {return int32_t(a-b)<0;}
inline unsigned IRAM_ATTR rxFrameSize() {return pcmRx?pcm12::RxFrameSize:Frame;}
void writeBytes(const void *data,size_t size) {
    const uint8_t *p=static_cast<const uint8_t*>(data);
    while(size) {
        unsigned room=uart_ll_get_txfifo_len(&UART0);
        if(!room)continue;
        const unsigned n=size<room?size:room;
        uart_ll_write_txfifo(&UART0,p,n);p+=n;size-=n;
    }
}
void line(const char *format,...) {
    char data[512];va_list args;va_start(args,format);
    int length=vsnprintf(data,sizeof(data),format,args);va_end(args);
    if(length>0)writeBytes(data,size_t(length)<sizeof(data)?length:sizeof(data)-1);
}
void println(const char *text) {line("%s\r\n",text);}
void flush() {while(!uart_ll_is_tx_idle(&UART0)) {}}
void flushRx() {uart_ll_rxfifo_rst(&UART0);uart_ll_clr_intsts_mask(&UART0,UINT32_MAX);}
bool initializeUart() {
    uart_config_t cfg={};cfg.baud_rate=Baud;cfg.data_bits=UART_DATA_8_BITS;
    cfg.parity=UART_PARITY_DISABLE;cfg.stop_bits=UART_STOP_BITS_1;
    cfg.flow_ctrl=UART_HW_FLOWCTRL_DISABLE;cfg.source_clk=UART_SCLK_XTAL;
    if(uart_param_config(UART_NUM_0,&cfg)!=ESP_OK ||
       uart_set_pin(UART_NUM_0,11,12,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE)!=ESP_OK)return false;
    // No Arduino Serial ISR or USB CDC competes for command/stream bytes.
    uart_ll_disable_intr_mask(&UART0,UINT32_MAX);flushRx();return true;
}

void stopRx() {
    if(!receiving)return;
    c5_rx_stop();c5_rx_get_stats(&lastRx);
    // Finish a frame already on the wire, preserving the next text/READY boundary.
    if(rxSend && rxRead!=rxWrite) {
        const unsigned remaining=rxFrameSize()-rxSend;
        writeBytes(rxQueue[rxRead]+rxSend,remaining);
        wire.bytes+=remaining;++wire.frames;
    }
    lastWire=wire;receiving=false;rxRead=rxWrite=rxFill=rxSend=0;flush();
}
bool startRx() {
    if(!receiveRequested || transmitting)return false;
    stopRx();
    const esp_err_t started=pcmRx?c5_rx_start_pcm(frequency,fine,profile):c5_rx_start(frequency,fine,profile);
    if(started!=ESP_OK) {
        receiveRequested=false;c5_radio_idle();println("ERR RX_RF");return false;
    }
    rxRead=rxWrite=rxFill=rxSend=0;wire=WireStats();rxUartDeadline=cycles();receiving=true;
    line("OK RX %llu %lu %s\n",(unsigned long long)c5_radio_frequency_hz(),
        (unsigned long)(pcmRx?pcm12::RxRate:ProfileRates[profile]),ProfileNames[profile]);flush();return true;
}
void IRAM_ATTR appendPcmRx(const uint8_t *frame,void *) {
    const unsigned next=(rxWrite+1)&(RxSlots-1);
    if(next==rxRead) {++wire.drops;return;}
    memcpy(rxQueue[rxWrite],frame,pcm12::RxFrameSize);
    rxWrite=next;
    const unsigned queued=(rxWrite+RxSlots-rxRead)&(RxSlots-1);
    if(queued>wire.maxQueue)wire.maxQueue=queued;
}
void IRAM_ATTR appendRx(uint32_t index,uint8_t value,uint16_t signal,void *) {
    if(!rxFill) {
        if(((rxWrite+1)&(RxSlots-1))==rxRead) {++wire.drops;return;}
        uint8_t *frame=rxQueue[rxWrite];frame[0]='M';frame[1]='P';frame[2]='X';frame[3]='3';
        for(unsigned i=0;i<4;++i)frame[4+i]=index>>(8*i);
        frame[8]=signal;frame[9]=signal>>8;
    }
    rxQueue[rxWrite][Header+rxFill++]=value;
    if(rxFill==Payload) {
        rxFill=0;rxWrite=(rxWrite+1)&(RxSlots-1);
        const unsigned queued=(rxWrite+RxSlots-rxRead)&(RxSlots-1);
        if(queued>wire.maxQueue)wire.maxQueue=queued;
    }
}
bool IRAM_ATTR pumpRx(void *) {
    const uint32_t now=cycles();
    control.expire(now);
    if(uart_ll_get_rxfifo_len(&UART0)) {
        uint8_t byte;
        uart_ll_read_rxfifo(&UART0,&byte,1);
        const ControlEvent event=control.push(byte,now);
        if(event!=ControlEvent::More) {
            if(event==ControlEvent::Line && pcmRx && control.applyLiveBlend()) control.clear();
            else {pendingControl=event;return false;}
        }
    }
    if(rxRead==rxWrite) {rxUartDeadline=now;return true;}
    if(int32_t(now-rxUartDeadline)<0)return true;
    const unsigned room=uart_ll_get_txfifo_len(&UART0);
    if(UART_LL_FIFO_DEF_LEN-room>wire.maxFifo)wire.maxFifo=UART_LL_FIFO_DEF_LEN-room;
    if(!room)return true;
    uart_ll_write_txfifo(&UART0,&rxQueue[rxRead][rxSend],1);
    ++rxSend;++wire.bytes;rxUartDeadline+=CpuHz/150000u;
    if(rxSend==rxFrameSize()) {rxSend=0;rxRead=(rxRead+1)&(RxSlots-1);++wire.frames;}
    return true;
}
void runRx() {
    if(pcmRx)c5_rx_run_pcm(appendPcmRx,pumpRx,nullptr);
    else c5_rx_run(appendRx,pumpRx,nullptr);
    if(pendingControl!=ControlEvent::More)stopRx();
}

void IRAM_ATTR txByte(uint8_t byte) {
    ++tx.received;txReceived=true;txLastCycles=cycles();
    if(pcmTx) {pcmIngress.push(byte);return;}
    if(byte==0x80) {byte=0;++tx.reserved;}
    if(c5_tx_feed(&byte,1)==1)++tx.accepted;else ++tx.dropped;
}
void IRAM_ATTR renderPcmTx(bool hot=false) {
    if(pcmIngress.read==pcmIngress.write || !c5_tx_free_samples())return;
    const uint8_t *frame=pcmIngress.frames[pcmIngress.read&pcm12::IngressMask];
    const uint32_t started=cycles();
    if(!c5_pcm_tx_dsp::pairPending())
        c5_pcm_tx_dsp::loadPair(frame+4+3*pcmIngress.pair);
    const int16_t mpx=c5_pcm_tx_dsp::renderSampleQ4(frame+4+pcm12::TxAudioBytes);
    tx.accepted+=c5_tx_enqueue_mpx_q4(mpx);
    if(!c5_pcm_tx_dsp::pairPending() && ++pcmIngress.pair==pcm12::TxPairs) {
        pcmIngress.pair=0;
        ++pcmIngress.read;
    }
    const uint32_t elapsed=cycles()-started;
    if(elapsed>pcmMaxRender)pcmMaxRender=elapsed;
    if(hot && elapsed>pcmMaxHotRender)pcmMaxHotRender=elapsed;
}
void IRAM_ATTR publishPcmCredit() {
    if(!pcmIngress.flow || !pcmIngress.ready)return;
    const uint32_t now=cycles();
    if(uint32_t(now-pcmIngress.lastCheck)<CpuHz/1000u)return;
    pcmIngress.lastCheck=now;
    const uint32_t limit=pcmIngress.credit(c5_tx_pcm_played());
    if(limit-pcmIngress.granted<pcm12::CreditStep &&
       uint32_t(now-pcmIngress.lastGrant)<CpuHz/20u)return;
    if(uart_ll_get_txfifo_len(&UART0)<25)return;
    uint8_t data[25]={'O','K',' ','P','C','M',' ','C','R','E','D','I','T',' '};
    char buffer[10];unsigned n=0;uint32_t remaining=limit;
    do {buffer[n++]=char('0'+remaining%10);remaining/=10;}while(remaining);
    unsigned cursor=14;
    while(n)data[cursor++]=buffer[--n];
    data[cursor++]='\n';
    uart_ll_write_txfifo(&UART0,data,cursor);
    pcmIngress.granted=limit;pcmIngress.lastGrant=now;
}
void IRAM_ATTR pumpTx(void *) {
    if((!pcmTx || c5_tx_pcm_pump_budget()>=PcmUartBudget) && uart_ll_get_rxfifo_len(&UART0)) {
        uint8_t byte;uart_ll_read_rxfifo(&UART0,&byte,1);txByte(byte);
    }
    if(pcmTx) {
        if(pcmIngress.error!=pcm12::TxError::None){c5_tx_stop();return;}
        if(c5_tx_pcm_pump_budget()>=PcmDspBudget)renderPcmTx(true);
        if(pcmIngress.flow && c5_tx_pcm_pump_budget()>=PcmCreditBudget)publishPcmCredit();
    }
    if((++txWatch&63u)!=0)return;
    const uint32_t errors=uart_ll_get_intraw_mask(&UART0)&UartErrors;
    if(errors) {
        if(errors&UART_RXFIFO_OVF_INT_RAW_M)++tx.overflow;
        if(errors&UART_FRM_ERR_INT_RAW_M)++tx.frame;
        if(errors&UART_PARITY_ERR_INT_RAW_M)++tx.parity;
        uart_ll_clr_intsts_mask(&UART0,errors);
        if(pcmTx) {pcmIngress.error=pcm12::TxError::Uart;c5_tx_stop();return;}
    }
    if(uint32_t(cycles()-txLastCycles)>=CpuHz/1000u*InputTimeoutMs)c5_tx_stop();
}
void finishTx() {
    c5_tx_stop();c5_tx_get_stats(&lastTx);lastTxWire=tx;
    lastTxMod=pcmTx?(c5_tx_hybrid_enabled()?"HYBRID":"PWM"):"LEGACY";
    const char *fault=pcmTx?pcm12::errorText(pcmIngress.error):nullptr;
    if(!fault)fault=c5_tx_fault();
    transmitting=false;flushRx();
    if(fault) {
        line("ERR %s\n",fault);
        const int64_t until=esp_timer_get_time()+120000;
        do {flushRx();delay(0);}while(esp_timer_get_time()<until);
    }
    if(pcmTx) {
        line("OK PCM TX frames=%lu input=%lu peak=%lu missed=%lu underrun=%lu tail=%lu fifo=%lu protocol=%u minq=%lu maxpair=%lu\n",
            (unsigned long)pcmIngress.read,(unsigned long)pcmIngress.write,(unsigned long)pcmIngress.peak,
            (unsigned long)lastTx.timer_skips,(unsigned long)(lastTx.underruns-lastTx.pcm_tail_underruns),
            (unsigned long)lastTx.pcm_tail_underruns,(unsigned long)(tx.overflow+tx.frame+tx.parity),
            pcmIngress.error==pcm12::TxError::None?0u:1u,(unsigned long)lastTx.min_queue,(unsigned long)pcmMaxRender);
        line("OK PCM WORK hot=%lu late=%lu\n",(unsigned long)pcmMaxHotRender,(unsigned long)lastTx.max_late_cycles);
    }
    // Original CB13 resumes the selected RX profile after the PCM stream ends.
    if(receiveRequested)startRx();
}
void beginTx(uint8_t requested,bool pcm=false,bool flow=false) {
    if(!receiveRequested) {println("ERR SELECT_RX");return;}
    stopRx();
    if(!(pcm?c5_tx_start_pcm(frequency,requested):c5_tx_start(frequency,requested))) {
        println("ERR TX_RF");startRx();return;
    }
    pcmTx=pcm;
    if(pcmTx) {pcmIngress.reset(flow);c5_pcm_tx_dsp::reset();pcmMaxRender=pcmMaxHotRender=0;}
    apwr=requested;tx=TxStats();txReceived=false;txWatch=0;
    static const uint8_t boundary[pcm12::RxFrameSize]={};
    writeBytes(boundary,pcmTx?sizeof(boundary):Frame);flush();
    flushRx();transmitting=true;txArmedAt=esp_timer_get_time();txLastReady=0;txLastCycles=cycles();
}
void pollTx() {
    const unsigned count=uart_ll_get_rxfifo_len(&UART0);
    for(unsigned n=0;n<count;++n) {uint8_t byte;uart_ll_read_rxfifo(&UART0,&byte,1);txByte(byte);}
    if(pcmTx) {
        if(pcmIngress.error!=pcm12::TxError::None){finishTx();return;}
        renderPcmTx();
    }
    const uint64_t now=esp_timer_get_time();
    if(!txReceived && (!txLastReady || now-txLastReady>=25000)) {
        const uint8_t ready[]={0xef,0xef,0xef,0xef};writeBytes(ready,sizeof(ready));txLastReady=now;
        if(pcmTx)pcmIngress.ready=true;
    }
    if(pcmTx)publishPcmCredit();
    if(c5_tx_queued_samples()>=StartLevel) {
        flush();c5_tx_run(pumpTx,nullptr);finishTx();return;
    }
    if((!txReceived && now-txArmedAt>=ArmTimeoutMs*1000u) ||
       (txReceived && uint32_t(cycles()-txLastCycles)>=CpuHz/1000u*InputTimeoutMs))finishTx();
}

bool parseFrequency(const char *text,uint64_t &value) {
    if(!text || !*text)return false;
    uint64_t number=0;
    for(const char *p=text;*p;++p) {
        if(*p<'0'||*p>'9')return false;
        const unsigned digit=unsigned(*p-'0');
        if(number>(UINT64_MAX-digit)/10u)return false;
        number=number*10u+digit;
    }
    value=number;return true;
}
bool parseUnsigned(const char *text,uint32_t &value) {
    uint64_t number;
    if(!parseFrequency(text,number)||number>UINT32_MAX)return false;
    value=(uint32_t)number;return true;
}
bool parseFine(const char *text,int32_t &value) {
    if(!text||!*text)return false;
    bool negative=*text=='-';if(negative||*text=='+')++text;
    uint32_t number;if(!parseUnsigned(text,number)||number>50000)return false;
    value=negative?-int32_t(number):int32_t(number);return true;
}
void diagnostics() {
    line("OK DIAG RX n=%lu inv=%lu skip=%lu tout=%lu drop=%lu late=%lu\n",
      (unsigned long)lastRx.samples,(unsigned long)lastRx.invalid,(unsigned long)lastRx.skipped,
      (unsigned long)lastRx.timeouts,(unsigned long)lastWire.drops,(unsigned long)lastRx.max_late_cycles);
    line("OK DIAG TX n=%lu under=%lu zero=%lu skip=%lu drop=%lu ov=%lu frame=%lu parity=%lu late=%lu\n",
      (unsigned long)lastTx.samples,(unsigned long)lastTx.underruns,(unsigned long)lastTx.zero_samples,
      (unsigned long)lastTx.timer_skips,(unsigned long)lastTxWire.dropped,
      (unsigned long)lastTxWire.overflow,(unsigned long)lastTxWire.frame,(unsigned long)lastTxWire.parity,
      (unsigned long)lastTx.max_late_cycles);
    line("OK DIAG V18 mode=%s pdm=%lu pwm=%lu fallback=%lu late_edges=%lu max_edge_late=%lu\n",
      lastTxMod,(unsigned long)lastTx.pdm_samples,
      (unsigned long)lastTx.pwm_samples,(unsigned long)lastTx.pdm_timing_fallbacks,
      (unsigned long)lastTx.pdm_late_edges,(unsigned long)lastTx.pdm_max_late_cycles);
    line("OK DIAG C5EST adc_bits=10 window=%lu source_hz=%lu iq_hz=%lu cycles_mean=%lu cycles_max=%lu\n",
      (unsigned long)lastRx.iq_window_samples,(unsigned long)lastRx.source_rate_hz,(unsigned long)lastRx.iq_rate_hz,
      (unsigned long)lastRx.mean_cycles_per_iq,(unsigned long)lastRx.max_read_cycles);
    line("OK DIAG RXRF peak_adc=%lu pcm_clipped=%lu unwraps=%lu cfo=%ld dc_i=%ld dc_q=%ld min_hz=%ld max_hz=%ld\n",
      (unsigned long)lastRx.peak,(unsigned long)lastRx.pcm_clipped,(unsigned long)lastRx.fm_unwraps,
      (long)lastRx.frequency_hz,(long)lastRx.dc_i_adc,(long)lastRx.dc_q_adc,
      (long)lastRx.discriminator_min_hz,(long)lastRx.discriminator_max_hz);
    line("OK DIAG RXGAIN updates=%lu index=%lu maximum=%lu\n",
      (unsigned long)lastRx.gain_updates,(unsigned long)lastRx.gain_index,(unsigned long)lastRx.gain_maximum);
    uint16_t rf=0,bb=0,attenuation=0;
    c5_tx_radio_power(&rf,&bb,&attenuation);
    line("OK DIAG TXRF band=%u rf=%u bb=%u nco=%u row=%u lo=%llu error=%s\n",
      c5_tx_radio_is_5g()?5u:2u,(unsigned)rf,(unsigned)bb,(unsigned)attenuation,
      c5_tx_radio_table_index(),(unsigned long long)c5_tx_radio_lo_hz(),
      c5_tx_radio_last_error());
    line("OK DIAG END\n");
}
void command(char *text) {
    char *save=nullptr;const char *name=strtok_r(text," \t",&save);if(!name)return;
    const char *value=strtok_r(nullptr," \t",&save);
    if(!value && !strcmp(name,"STATUS")) {println("OK STATUS CB_FM_STEREO 4");return;}
    if(!strcmp(name,"TXMOD")) {
        if(value) {
            const bool hybrid=!strcmp(value,"HYBRID");
            if((!hybrid && strcmp(value,"PWM")) || strtok_r(nullptr," \t",&save)) {
                println("ERR TXMOD");return;
            }
            if(!c5_tx_set_hybrid(hybrid)){println("ERR TX_BUSY");return;}
        }
        line("OK TXMOD %s\n",c5_tx_hybrid_enabled()?"HYBRID":"PWM");return;
    }
    if(!value && !strcmp(name,"CAPS")) {
        println("OK CAPS PCM12");println("OK PCM FLOW");println("OK RXBLEND 1");return;
    }
    if(!value && !strcmp(name,"CAPABILITIES?")) {
        constexpr const char *bands="2401000000-2482500000,5180000000-5885000000";
        line("OK CAPABILITIES RX=%s TX=%s\n",bands,bands);return;
    }
    if(!value && !strcmp(name,"STOP")) {receiveRequested=false;stopRx();c5_radio_idle();println("OK STOP");return;}
    if(!value && !strcmp(name,"DIAG")) {diagnostics();return;}
#if CB13_BENCH_GAIN
    if(!strcmp(name,"GAIN")&&value) {c5_radio_set_rx_gain(atoi(value));println("OK GAIN");return;}
#endif
    const bool flow=!strcmp(name,"TXFLOW");
    const bool transmitPcm=flow||!strcmp(name,"TXPCM");
    if(transmitPcm||!strcmp(name,"TX")) {
        uint32_t requested;
        if(!parseUnsigned(value,requested)||requested>191||strtok_r(nullptr," \t",&save)) {println("ERR TX_APWR");return;}
        beginTx(uint8_t(requested),transmitPcm,flow);return;
    }
    const bool receivePcm=!strcmp(name,"RXPCM");
    if((!receivePcm&&strcmp(name,"RX"))||!value) {println("ERR COMMAND");return;}
    uint64_t selected;
    if(!parseFrequency(value,selected)) {println("ERR FREQUENCY");return;}
    if(selected>=1 && selected<=13)selected=(2407u+5u*selected)*UINT64_C(1000000)+312500u;
    if(!c5_rx_frequency_valid(selected)) {println("ERR FREQUENCY");return;}
    const char *mode=strtok_r(nullptr," \t",&save);unsigned chosen=3;
    for(unsigned n=0;n<3;++n)if(mode&&!strcmp(mode,ProfileNames[n]))chosen=n;
    if(chosen==3) {println("ERR MODE");return;}
    const char *offset=strtok_r(nullptr," \t",&save);int32_t selectedFine=0;
    if((offset&&!parseFine(offset,selectedFine))||strtok_r(nullptr," \t",&save)) {println("ERR FINE");return;}
    c5_rx_pcm_set_blend(-1);
    frequency=selected;profile=chosen;fine=selectedFine;pcmRx=receivePcm;receiveRequested=true;
}
} // namespace

extern "C" void cb_fm_stereo_run() {
    if(!initializeUart() || !c5_tx_init())for(;;)delay(1000);
    for(;;) {
        if(transmitting) {pollTx();continue;}
        if(pendingControl==ControlEvent::QuickTx) {
            pendingControl=ControlEvent::More;control.clear();beginTx(apwr);continue;
        }
        if(pendingControl==ControlEvent::Line) {
            pendingControl=ControlEvent::More;
            if(control.invalid) println("ERR COMMAND");
            else if(!(pcmRx && receiveRequested && control.applyLiveBlend())) command(control.text);
            control.clear();continue;
        }
        if(receiving) {runRx();continue;}
        const uint32_t now=cycles();
        control.expire(now);
        if(uart_ll_get_rxfifo_len(&UART0)) {
            uint8_t byte;uart_ll_read_rxfifo(&UART0,&byte,1);
            pendingControl=control.push(byte,now);
        } else if(control.partial()) continue;
        else if(receiveRequested) startRx();
        else delay(1);
    }
}
