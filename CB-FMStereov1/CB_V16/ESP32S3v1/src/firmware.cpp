/* SPDX-License-Identifier: GPL-3.0-or-later
 * CB_FM_STEREOv13_Arduino wire compatibility for ESP32.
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
#include "esp_cpu.h"
#include "xtensa/xtruntime.h"
#include "e32_radio.h"
#include "e32_rx.h"
#include "e32_tx.h"
#include "e32_pdm20.h"
#include "s3_ulp.h"
#include "e32_rx_pcm.h"
#include "e32_tx_radio.h"
#include "e32_pcm_tx_dsp.h"
#include "pcm12_wire.h"
#include "e32_pcm_tx_credit.h"
#include "e32_adc_bench.h"
#include "esp_rom_crc.h"
#ifndef CB13_BENCH_GAIN
#define CB13_BENCH_GAIN 0
#endif

namespace {
constexpr uint32_t CpuHz=240000000,Baud=1500000,StartLevel=E32_TX_START_LEVEL;
constexpr uint32_t WireBytesPerSecond=Baud/10u;
constexpr uint32_t MinFrequency=2401000000u,MaxFrequency=2482500000u;
constexpr uint32_t InputTimeoutMs=150,ArmTimeoutMs=1200;
constexpr unsigned Payload=128,Header=10,Frame=138,RxSlots=8;
// PCM12 UART service runs entirely on Core 0 during emission.
constexpr uint32_t PcmStartQuiet=CpuHz/5000u;
constexpr uint32_t UartErrors=UART_RXFIFO_OVF_INT_RAW_M|UART_FRM_ERR_INT_RAW_M|UART_PARITY_ERR_INT_RAW_M;
const char *const ProfileNames[]={"HQ","ROBUST","MONO"};
const uint32_t ProfileRates[]={120000,96000,48000};
uint32_t frequency=2442312500u;
int32_t fine=0;
unsigned profile=0;
uint8_t apwr=63;
bool receiveRequested=false,receiving=false,transmitting=false;
bool pcmRx=false,pcmTx=false;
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
        if (!*p) e32_rx_pcm_set_blend(percent);
        return true;
    }
};
ControlInput control;
ControlEvent pendingControl = ControlEvent::More;
DRAM_ATTR uint8_t rxQueue[RxSlots][pcm12::RxFrameSize];
#if CB13_BENCH_IQ
bool benchWirePattern=false,benchRawArmed=false;
#endif
uint16_t rxRead=0,rxWrite=0,rxFill=0,rxSend=0;
uint32_t rxUartDeadline=0;
uint32_t rxUartRemainder=0;
struct WireStats {uint32_t bytes=0,frames=0,drops=0,maxQueue=0,maxFifo=0;};
WireStats wire,lastWire;
e32_rx_stats_t lastRx={};
e32_tx_stats_t lastTx={};
struct TxStats {
    uint32_t received=0,accepted=0,dropped=0,overflow=0,frame=0,parity=0,reserved=0;
    uint32_t grants=0,readySignals=0,maxCreditStep=0,creditDeferrals=0;
};
TxStats tx,lastTxWire;
bool txReceived=false;
uint32_t txLastCycles=0,txWatch=0;
uint64_t txArmedAt=0,txLastReady=0;
DRAM_ATTR pcm12::Ingress pcmIngress;
DRAM_ATTR pcm12::CreditLine creditLine;
constexpr unsigned PcmReadyBytes=pcm12::RxFrameSize+4;
static_assert(pcm12::IngressFrames*pcm12::MpxPerFrame>=StartLevel,"Initial credit must cover prefill");
unsigned readyCursor=PcmReadyBytes;
uint32_t nextReadyByte=0;
bool repeatCredit=false;
bool workerClockPending=false;
uint32_t pcmMinIngress=UINT32_MAX,pcmEmptyIngress=0;
uint32_t pcmMaxRender=0,pcmMaxHotRender=0;

inline uint32_t IRAM_ATTR cycles() {return esp_cpu_get_cycle_count();}
inline bool before(uint32_t a,uint32_t b) {return int32_t(a-b)<0;}
inline unsigned IRAM_ATTR rxFrameSize() {return pcmRx?pcm12::RxFrameSize:Frame;}
static inline __attribute__((always_inline)) uint8_t readMaskedByte() {
    uint8_t value;
    uart_ll_read_rxfifo(&UART0,&value,1);
    return value;
}
uint8_t IRAM_ATTR readByte() {
    // CPU-3.21: an interrupt during an APB FIFO read can stall the bus.
    const uint32_t saved=XTOS_SET_INTLEVEL(15);
    const uint8_t value=readMaskedByte();
    XTOS_RESTORE_INTLEVEL(saved);
    return value;
}
void writeBytes(const void *data,size_t size) {
    const uint8_t *p=static_cast<const uint8_t*>(data);
    while(size) {
        while(!uart_ll_get_txfifo_len(&UART0)) {}
        uart_ll_write_txfifo(&UART0,p,1);++p;--size;
        // Classic UART FIFO count can lag an AHB burst. Keep control text
        // below line rate, as for MPX, instead of refilling a nearly full FIFO.
        const uint32_t until=cycles()+CpuHz/WireBytesPerSecond;
        while(before(cycles(),until)) {}
    }
}
void line(const char *format,...) {
    char data[512];va_list args;va_start(args,format);
    int length=vsnprintf(data,sizeof(data),format,args);va_end(args);
    if(length>0)writeBytes(data,size_t(length)<sizeof(data)?length:sizeof(data)-1);
}
void println(const char *text) {line("%s\r\n",text);}
void flush() {while(!uart_ll_is_tx_idle(&UART0)) {}}
void flushRx() {
    // The classic reset helper drains the APB FIFO by reading it.
    const uint32_t saved=XTOS_SET_INTLEVEL(15);
    uart_ll_rxfifo_rst(&UART0);uart_ll_clr_intsts_mask(&UART0,UINT32_MAX);
    XTOS_RESTORE_INTLEVEL(saved);
}
bool initializeUart() {
    uart_config_t cfg={};cfg.baud_rate=Baud;cfg.data_bits=UART_DATA_8_BITS;
    cfg.parity=UART_PARITY_DISABLE;cfg.stop_bits=UART_STOP_BITS_1;
    cfg.flow_ctrl=UART_HW_FLOWCTRL_DISABLE;cfg.source_clk=UART_SCLK_APB;
    if(uart_param_config(UART_NUM_0,&cfg)!=ESP_OK ||
       uart_set_pin(UART_NUM_0,43,44,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE)!=ESP_OK)return false;
    // No Arduino Serial ISR or USB CDC competes for command/stream bytes.
    uart_ll_disable_intr_mask(&UART0,UINT32_MAX);flushRx();return true;
}

void stopRx() {
#if CB13_BENCH_IQ
    if(benchRawArmed) {e32_rx_stop();benchRawArmed=false;}
#endif
    if(!receiving)return;
    e32_rx_stop();e32_rx_get_stats(&lastRx);
    // Finish a frame already on the wire, preserving the next text/READY boundary.
    if(rxSend && rxRead!=rxWrite) {
        const unsigned remaining=rxFrameSize()-rxSend;
        writeBytes(rxQueue[rxRead]+rxSend,remaining);
        wire.bytes+=remaining;++wire.frames;
    }
    lastWire=wire;receiving=false;rxRead=rxWrite=rxFill=rxSend=0;flush();
}
bool vectorPassed=false, rxVectorPassed=false, plannerPassed=false;
bool startRx() {
    if(!receiveRequested || transmitting)return false;
    if(!rxVectorPassed && pcmRx){receiveRequested=false;println("ERR RX_SIMD");return false;}
    stopRx();
    const esp_err_t started=pcmRx?e32_rx_start_pcm(frequency,fine,profile):e32_rx_start(frequency,fine,profile);
    if(started!=ESP_OK) {
        receiveRequested=false;e32_radio_idle();line("ERR RX_RF %d\n",int(started));return false;
    }
    rxRead=rxWrite=rxFill=rxSend=0;wire=WireStats();rxUartDeadline=cycles();rxUartRemainder=0;receiving=true;
    line("OK RX %lu %lu %s\n",(unsigned long)e32_radio_frequency_hz(),
        (unsigned long)(pcmRx?pcm12::RxRate:ProfileRates[profile]),ProfileNames[profile]);flush();return true;
}
uint8_t *IRAM_ATTR commitPcmRx(void *) {
    const unsigned next=(rxWrite+1)&(RxSlots-1);
    if(next==rxRead) {
        ++wire.drops;
    } else {
        rxWrite=next;
        const unsigned queued=(rxWrite+RxSlots-rxRead)&(RxSlots-1);
        if(queued>wire.maxQueue)wire.maxQueue=queued;
    }
    return rxQueue[rxWrite];
}
void IRAM_ATTR appendRx(uint32_t index,uint8_t value,uint16_t signal,void *) {
#if CB13_BENCH_IQ
    if(benchWirePattern) {
        uint32_t x=index^0x6d2b79f5u;
        x^=x<<13;x^=x>>17;x^=x<<5;
        value=uint8_t(x>>24);if(value==0x80u)value=0;
    }
#endif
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
    if(uart_ll_get_rxfifo_len(&UART0)) {
        const uint8_t byte=readMaskedByte();
        const uint32_t receivedAt=cycles();
        control.expire(receivedAt);
        const ControlEvent event=control.push(byte,receivedAt);
        if(event!=ControlEvent::More) {
            if(event==ControlEvent::Line && pcmRx && control.applyLiveBlend()) control.clear();
            else {pendingControl=event;return false;}
        }
    }
    const uint32_t now=cycles();
    if(rxRead==rxWrite) {rxUartDeadline=now;rxUartRemainder=0;return true;}
    if(int32_t(now-rxUartDeadline)<0)return true;
    const unsigned room=uart_ll_get_txfifo_len(&UART0);
    if(UART_LL_FIFO_DEF_LEN-room>wire.maxFifo)wire.maxFifo=UART_LL_FIFO_DEF_LEN-room;
    if(!room)return true;
    uart_ll_write_txfifo(&UART0,&rxQueue[rxRead][rxSend],1);
    ++rxSend;++wire.bytes;rxUartDeadline+=CpuHz/WireBytesPerSecond;
    rxUartRemainder+=CpuHz%WireBytesPerSecond;
    if(rxUartRemainder>=WireBytesPerSecond) {rxUartRemainder-=WireBytesPerSecond;++rxUartDeadline;}
    if(rxSend==rxFrameSize()) {
        rxSend=0;rxRead=(rxRead+1)&(RxSlots-1);++wire.frames;
        // A partial line can outlive the 32-bit cycle counter. Expire it on
        // frame boundaries, keeping the ordinary per-IQ pump path unchanged.
        if(control.partial())control.expire(now);
    }
    return true;
}
void runRx() {
    if(pcmRx)e32_rx_run_pcm(rxQueue[rxWrite],commitPcmRx,pumpRx,nullptr);
    else e32_rx_run(appendRx,pumpRx,nullptr);
    if(pendingControl!=ControlEvent::More)stopRx();
}

void IRAM_ATTR txByte(uint8_t byte) {
    ++tx.received;txReceived=true;txLastCycles=cycles();
    if(pcmTx) {pcmIngress.push(byte);return;}
    if(byte==0x80) {byte=0;++tx.reserved;}
    if(e32_tx_feed(&byte,1)==1)++tx.accepted;else ++tx.dropped;
}
bool IRAM_ATTR renderPcmTx(bool hot=false) {
    const uint32_t index=pcmIngress.readIndex();
    if(index==pcmIngress.writeIndex() || !e32_tx_free_samples())return false;
    const uint8_t *frame=pcmIngress.frames[index&pcm12::IngressMask];
    const uint32_t started=cycles();
    if(!e32_pcm_tx_dsp::pairPending())
        e32_pcm_tx_dsp::loadPair(frame+4+3*pcmIngress.pair);
    const int16_t mpxQ4=e32_pcm_tx_dsp::renderSampleQ4(frame+4+pcm12::TxAudioBytes);
    tx.accepted+=e32_tx_enqueue_mpx_q4(mpxQ4);
    if(!e32_pcm_tx_dsp::pairPending() && ++pcmIngress.pair==pcm12::TxPairs) {
        pcmIngress.pair=0;
        pcmIngress.releaseFrame(index);
    }
    const uint32_t elapsed=cycles()-started;
    if(elapsed>pcmMaxRender)pcmMaxRender=elapsed;
    if(hot && elapsed>pcmMaxHotRender)pcmMaxHotRender=elapsed;
    return true;
}
void IRAM_ATTR pumpTx(void *);
void IRAM_ATTR producePcmTx(void *) {
    if(!e32_tx_is_active())return;
    // CCOUNT epochs of the two cores need not match. Rebase the UART
    // timers on Core 0 after the READY/GO handoff.
    if(workerClockPending) {
        const uint32_t now=cycles();
        txLastCycles=now; pcmIngress.lastCheck=now; pcmIngress.lastGrant=now;
        workerClockPending=false;
    }
    pumpTx(nullptr);
    if(!e32_tx_is_active()) return;
    if(renderPcmTx(true))return;
    // The browser ends PCMT by ceasing writes. Only declare a drained stream
    // at a complete frame boundary after a sustained idle interval, and with
    // at most the last 1 ms of plans left. Truncations stay hard faults.
    if(pcmIngress.indexed && !pcmIngress.magicBytes && !pcmIngress.bodyBytes &&
       pcmIngress.readIndex()==pcmIngress.writeIndex() &&
       e32_tx_queued_samples()<=120 && cycles()-txLastCycles>=CpuHz/40u &&
       !uart_ll_get_rxfifo_len(&UART0)) e32_tx_finish();
    // No block or SDK call while IRQs are masked. The worker keeps polling
    // UART even when the plan ring is full.
    const uint32_t started=cycles();
    while(uint32_t(cycles()-started)<CpuHz/1000000u) {}
}
// Advertise only a line whose terminating newline has reached the UART. A
// transiently full FIFO retains the entire staged value and write position.
void IRAM_ATTR writeCreditByte() {
    const uint8_t b=creditLine.byte();
    uart_ll_write_txfifo(&UART0,&b,1);
    creditLine.written(b);
    if(creditLine.phase==pcm12::CreditLine::Idle) {
        pcmIngress.granted=creditLine.limit;
        pcmIngress.lastGrant=cycles();
        ++tx.grants;
    }
}
void IRAM_ATTR stepPcmCredit(bool priming) {
    if(!pcmIngress.flow || !pcmIngress.ready)return;
    if(creditLine.phase==pcm12::CreditLine::Digits) {
        creditLine.makeDigit();
        return;
    }
    if(creditLine.phase==pcm12::CreditLine::Bytes) {
        // Keep the original half-FIFO allowance for the classic APB count lag.
        if(uart_ll_get_txfifo_len(&UART0)>=64)writeCreditByte();
        return;
    }
    const uint32_t now=cycles();
    if(!repeatCredit && uint32_t(now-pcmIngress.lastCheck)<CpuHz/1000u)return;
    pcmIngress.lastCheck=now;
    const uint32_t limit=priming?pcm12::IngressFrames:pcmIngress.credit(e32_tx_pcm_played());
    if(!repeatCredit && limit-pcmIngress.granted<pcm12::CreditStep &&
       uint32_t(now-pcmIngress.lastGrant)<CpuHz/20u)return;
    repeatCredit=false;
    creditLine.begin(limit);
}
void IRAM_ATTR watchTx() {
    const uint32_t errors=uart_ll_get_intraw_mask(&UART0)&UartErrors;
    if(errors) {
        if(errors&UART_RXFIFO_OVF_INT_RAW_M)++tx.overflow;
        if(errors&UART_FRM_ERR_INT_RAW_M)++tx.frame;
        if(errors&UART_PARITY_ERR_INT_RAW_M)++tx.parity;
        uart_ll_clr_intsts_mask(&UART0,errors);
        if(pcmTx) {pcmIngress.error=pcm12::TxError::Uart;e32_tx_stop();return;}
    }
    if(uint32_t(cycles()-txLastCycles)>=CpuHz/1000u*InputTimeoutMs) {
        // Don't cut already buffered PCM after a brief serial pause.
        if(!pcmTx || (!e32_tx_queued_samples() && pcmIngress.readIndex()==pcmIngress.writeIndex()))
            e32_tx_stop();
    }
}
void IRAM_ATTR pumpTx(void *) {
    if(!pcmTx) {
        if(uart_ll_get_rxfifo_len(&UART0))txByte(readMaskedByte());
        if((++txWatch&63u)==0)watchTx();
        return;
    }
    // Core 0 is the sole owner of UART and ingress during PCM12 TX.
    // Single byte FIFO reads retain the original classic-ESP32 workaround.
    const unsigned turn=++txWatch;
    if((turn&63u)==0) {
        watchTx();
        const uint32_t available=pcmIngress.writeIndex()-pcmIngress.readIndex();
        if(available<pcmMinIngress)pcmMinIngress=available;
        if(!available)++pcmEmptyIngress;
        if(!e32_tx_is_active())return;
    }
    if(uart_ll_get_rxfifo_len(&UART0)) {
        txByte(readMaskedByte());
        if(pcmIngress.error!=pcm12::TxError::None) {e32_tx_stop();return;}
    }
    if(pcmIngress.flow && !(turn&3u)) {
        const uint32_t started=cycles();
        stepPcmCredit(false);
        const uint32_t elapsed=cycles()-started;
        if(elapsed>tx.maxCreditStep)tx.maxCreditStep=elapsed;
    }
}
// Do not concatenate a partial ASCII credit with ERR, the TX report or RX.
// No RF deadline applies here. A line with no bytes on the wire can be dropped.
void finishCreditLine() {
    if(creditLine.phase==pcm12::CreditLine::Bytes && creditLine.position) {
        while(creditLine.phase==pcm12::CreditLine::Bytes) {
            if(uart_ll_get_txfifo_len(&UART0)>=64)writeCreditByte();
        }
    }
    creditLine.phase=pcm12::CreditLine::Idle;
}
unsigned drySession=0;
bool verifyPdm() {
    uint32_t residue=E32_PDM_RESIDUE_INIT;
    for(int32_t input=-32768;input<=32767;++input) {
        const int32_t bounded=input<-32752?-32752:input>32752?32752:input;
        unsigned initial=residue;
        const uint32_t plan=e32_pdm_plan((int16_t)input,&residue);
        const unsigned base=plan>>E32_PDM_BASE_SHIFT;
        if(base<8 || base>10 || residue>=E32_PDM_RESIDUE_LIMIT) return false;
        int32_t total=0;
        for(unsigned i=0;i<E32_PDM_CELLS;i++){
            const int32_t k=(base+((plan>>i)&1u));
            total+=(k-9)*(int32_t)e32_pdm_cell_cycles(i);
        }
        const int32_t expected=(bounded*3+32752)*2000;
        const int32_t diff=expected-total*65504;
        const int32_t unit=E32_PDM_CELL_REMAINDER?1:E32_PDM_CELL_CYCLES;
        if(diff!=((int32_t)residue-(int32_t)initial)*unit) return false;
    }
    return true;
}
void finishTx() {
    e32_tx_stop();e32_tx_get_stats(&lastTx);
    if(lastTx.pdm_cells || lastTx.pdm_missed_cells)
        s3_ulp_submit(lastTx.pdm_max_late_cycles,lastTx.pdm_late_cells,lastTx.pdm_missed_cells);
    const char *fault=pcmTx?pcm12::errorText(pcmIngress.error):nullptr;
    if(!fault)fault=e32_tx_fault();
    if(pcmTx)finishCreditLine();
    lastTxWire=tx;
    transmitting=false;flushRx();
    if(fault) {
        if(pcmTx) {
            line("ERR %s | n=%lu q=%lu u=%lu l=%lu d=%lu e=%lu fc=%ld ip=%lu iz=%lu\n",fault,
                (unsigned long)lastTx.samples,(unsigned long)lastTx.min_queue,
                (unsigned long)lastTx.underruns,(unsigned long)lastTx.pdm_late_cells,
                (unsigned long)((uint64_t)lastTx.pdm_max_late_cycles*1000u/240u),
                (unsigned long)lastTx.pdm_writes,(long)lastTx.pdm_fault_cell,
                (unsigned long)(pcmMinIngress==UINT32_MAX?0:pcmMinIngress),(unsigned long)pcmEmptyIngress);
            flush();
        } else line("ERR %s\n",fault);
        const int64_t until=esp_timer_get_time()+120000;
        do {flushRx();delay(0);}while(esp_timer_get_time()<until);
    }
    if(pcmTx) {
        line("OK PCM TX frames=%lu input=%lu peak=%lu missed=%lu underrun=%lu tail=%lu fifo=%lu protocol=%u minq=%lu maxpair=%lu\n",
            (unsigned long)pcmIngress.readIndex(),(unsigned long)pcmIngress.writeIndex(),(unsigned long)pcmIngress.peak,
            (unsigned long)lastTx.timer_skips,(unsigned long)(lastTx.underruns-lastTx.pcm_tail_underruns),
            (unsigned long)lastTx.pcm_tail_underruns,(unsigned long)(tx.overflow+tx.frame+tx.parity),
            pcmIngress.error==pcm12::TxError::None?0u:1u,(unsigned long)lastTx.min_queue,(unsigned long)pcmMaxRender);
        line("OK PCM WORK hot=%lu late=%lu cores=%u\n",(unsigned long)pcmMaxHotRender,
            (unsigned long)lastTx.max_late_cycles,e32_tx_last_used_worker()?2u:1u);
    }
    if(drySession==2)e32_radio_idle();
    // Universal16v14-DEMO recognizes this legacy completion token for file PTT.
    // n counts multiplex samples, independent of our internal PDM density.
    if(pcmTx && !fault && pcmIngress.indexed &&
       pcmIngress.readIndex()==pcmIngress.writeIndex() &&
       lastTx.samples==pcmIngress.readIndex()*pcm12::MpxPerFrame &&
       !lastTx.underruns && !lastTx.pdm_missed_cells && !tx.overflow && !tx.frame && !tx.parity)
        line("OK PDM10_END n=%lu u=0 f=0\n",(unsigned long)lastTx.samples);
    // Original CB13 resumes the selected RX profile after the PCM stream ends.
    if(receiveRequested)startRx();
}
void beginTx(uint8_t requested,bool pcm=false,bool flow=false,unsigned offline=0) {
    // Both the TX command and the quick-TX shortcut must stay out of Legacy.
    if(!pcm) {println("ERR TX_LEGACY_DISABLED");return;}
    if(!vectorPassed || !plannerPassed) {println("ERR S3_SELFTEST");return;}
    if(offline && (receiving || receiveRequested || requested)) {println("ERR DRY_IDLE");return;}
    if(!offline && !receiveRequested) {println("ERR SELECT_RX");return;}
    drySession=offline;
    stopRx();
    if(!(offline==2?s3_reg_start():offline==1?s3_dry_start():e32_tx_start_pcm(frequency,requested))) {
        println("ERR TX_RF");if(offline==2)e32_radio_idle();else startRx();return;
    }
    pcmTx=pcm;
    if(pcmTx) {
#if E32_V4_TX_COMPENSATION
        e32_pcm_tx_dsp::prepareCarrier(frequency);
#endif
        pcmIngress.reset(flow);e32_pcm_tx_dsp::reset();pcmMaxRender=pcmMaxHotRender=0;
        creditLine.phase=pcm12::CreditLine::Idle;repeatCredit=false;workerClockPending=true;
        pcmMinIngress=UINT32_MAX;pcmEmptyIngress=0;
        // The initial zero fence is sent below before input is enabled.
        readyCursor=pcm12::RxFrameSize;
        nextReadyByte=cycles();
    }
    apwr=requested;tx=TxStats();txReceived=false;txWatch=0;
    static const uint8_t boundary[pcm12::RxFrameSize]={};
    writeBytes(boundary,pcmTx?sizeof(boundary):Frame);flush();
    flushRx();transmitting=true;txArmedAt=esp_timer_get_time();txLastReady=0;txLastCycles=cycles();
}
// The reader requires a fresh fence of 400 zeros for EVERY READY marker.
// During retries drain RX on every poll and pace the classic UART output.
void servicePcmArm(uint64_t now,bool havePcm) {
    if(readyCursor==PcmReadyBytes) {
        if(creditLine.phase!=pcm12::CreditLine::Idle || havePcm || now-txLastReady<25000u) {
            stepPcmCredit(true);
            return;
        }
        readyCursor=0;nextReadyByte=cycles();
    }
    const uint32_t tick=cycles();
    if(before(tick,nextReadyByte) || uart_ll_get_txfifo_len(&UART0)<64)return;
    const uint8_t b=readyCursor<pcm12::RxFrameSize?0:0xef;
    uart_ll_write_txfifo(&UART0,&b,1);
    nextReadyByte=tick+CpuHz/WireBytesPerSecond;
    if(++readyCursor==PcmReadyBytes) {
        ++tx.readySignals;txLastReady=now;pcmIngress.ready=true;repeatCredit=true;
    }
}
void pollTx() {
    const unsigned count=uart_ll_get_rxfifo_len(&UART0);
    for(unsigned n=0;n<count;++n)txByte(readByte());
    if(pcmTx) {
        if(pcmIngress.error!=pcm12::TxError::None){finishTx();return;}
        renderPcmTx();
    }
    const uint64_t now=esp_timer_get_time();
    const bool validInput=pcmTx?(pcmIngress.indexed || pcmIngress.magicBytes==4):txReceived;
    if(pcmTx)servicePcmArm(now,validInput);
    else if(!txReceived && (!txLastReady || now-txLastReady>=25000)) {
        const uint8_t ready[]={0xef,0xef,0xef,0xef};writeBytes(ready,sizeof(ready));txLastReady=now;
    }
    const bool readyForRf=!pcmTx || (readyCursor==PcmReadyBytes &&
        creditLine.phase==pcm12::CreditLine::Idle && uart_ll_is_tx_idle(&UART0) &&
        (!pcmIngress.flow || uint32_t(cycles()-txLastCycles)>=PcmStartQuiet));
    const bool shortStream=pcmTx && pcmIngress.indexed && !pcmIngress.magicBytes &&
        !pcmIngress.bodyBytes && pcmIngress.readIndex()==pcmIngress.writeIndex() &&
        e32_tx_queued_samples()>0 && e32_tx_queued_samples()<StartLevel &&
        uint32_t(cycles()-txLastCycles)>=CpuHz/16u;
    if((e32_tx_queued_samples()>=StartLevel || shortStream) && readyForRf) {
        if(shortStream)e32_tx_finish();
        if(!pcmTx)flush();
        e32_tx_run(pumpTx,nullptr,pcmTx?producePcmTx:nullptr);finishTx();return;
    }
    if((!validInput && now-txArmedAt>=ArmTimeoutMs*1000u) ||
       (validInput && uint32_t(cycles()-txLastCycles)>=CpuHz/1000u*InputTimeoutMs))finishTx();
}

bool parseUnsigned(const char *text,uint32_t &value) {
    if(!text || !*text)return false;
    uint64_t number=0;
    for(const char *p=text;*p;++p) {
        if(*p<'0'||*p>'9')return false;
        number=number*10+unsigned(*p-'0');if(number>UINT32_MAX)return false;
    }
    value=number;return true;
}
bool parseFine(const char *text,int32_t &value) {
    if(!text||!*text)return false;
    bool negative=*text=='-';if(negative||*text=='+')++text;
    uint32_t number;if(!parseUnsigned(text,number)||number>50000)return false;
    value=negative?-int32_t(number):int32_t(number);return true;
}
void s3info() {
    line("OK S3INFO ESP32S3v1 rev=1.1 cpu=%u pdm=%u cells_hz=%u simd=%u rxsimd=%u planner=%u ulp=%u dry=%u\n",
         unsigned(getCpuFrequencyMhz()),unsigned(E32_PDM_CELLS),unsigned(E32_PDM_CELLS*120000u),
         unsigned(vectorPassed),unsigned(rxVectorPassed),unsigned(plannerPassed),unsigned(s3_ulp_selftest()),unsigned(drySession));
}
void diagnostics() {
    const s3_ulp_stats_t st=s3_ulp_stats();
    line("OK DIAG S3 ulp=%u blocks=%u late=%u missed=%u worst=%u dropped=%u pending=%u dry=%u\n",
       unsigned(st.ready),unsigned(st.blocks),unsigned(st.late_blocks),unsigned(st.missed_blocks),
       unsigned(st.max_late_cycles),unsigned(st.dropped),unsigned(st.pending),unsigned(drySession));
    line("OK DIAG RX n=%lu inv=%lu skip=%lu tout=%lu drop=%lu late=%lu\n",
      (unsigned long)lastRx.samples,(unsigned long)lastRx.invalid,(unsigned long)lastRx.skipped,
      (unsigned long)lastRx.timeouts,(unsigned long)lastWire.drops,(unsigned long)lastRx.max_late_cycles);
    line("OK DIAG TX n=%lu under=%lu zero=%lu skip=%lu drop=%lu ov=%lu frame=%lu parity=%lu late=%lu startup=%lu\n",
      (unsigned long)lastTx.samples,(unsigned long)lastTx.underruns,(unsigned long)lastTx.zero_samples,
      (unsigned long)lastTx.timer_skips,(unsigned long)lastTxWire.dropped,
      (unsigned long)lastTxWire.overflow,(unsigned long)lastTxWire.frame,(unsigned long)lastTxWire.parity,
      (unsigned long)lastTx.max_late_cycles,(unsigned long)lastTx.startup_cycles);
    line("OK DIAG S3EST window=%lu source_hz=%lu iq_hz=%lu\n",
      (unsigned long)lastRx.iq_window_samples,(unsigned long)lastRx.source_rate_hz,(unsigned long)lastRx.iq_rate_hz);
    line("OK DIAG RXCPU cycles_mean=%lu cycles_max=%lu profiling=%u captured=%lu done_high=%lu\n",
      (unsigned long)lastRx.mean_cycles_per_iq,(unsigned long)lastRx.max_read_cycles,(unsigned)E32_RX_PROFILE,
      (unsigned long)lastRx.captured,(unsigned long)lastRx.clear_still_high);
    line("OK DIAG RXRF peak_adc=%lu pcm_clipped=%lu unwraps=%lu cfo=%ld dc_i=%ld dc_q=%ld min_hz=%ld max_hz=%ld\n",
      (unsigned long)lastRx.peak,(unsigned long)lastRx.pcm_clipped,(unsigned long)lastRx.fm_unwraps,
      (long)lastRx.frequency_hz,(long)lastRx.dc_i_adc,(long)lastRx.dc_q_adc,
      (long)lastRx.discriminator_min_hz,(long)lastRx.discriminator_max_hz);
    line("OK DIAG RXGAIN updates=%lu index=%lu maximum=%lu held=%lu\n",
      (unsigned long)lastRx.gain_updates,(unsigned long)lastRx.gain_index,(unsigned long)lastRx.gain_maximum,
      (unsigned long)lastRx.gain_held_slots);
#if CB13_BENCH_IQ
    line("OK DIAG RFW gain=%08lx pbus=%08lx iq=%08lx adc=%08lx bb=%08lx\n",
      (unsigned long)lastRx.bench_gain_word,(unsigned long)lastRx.bench_pbus_word,
      (unsigned long)lastRx.bench_iq_word,(unsigned long)lastRx.bench_adc_word,
      (unsigned long)lastRx.bench_bb_word);
    uint16_t gainCode=0;
    const bool gainCodeValid=e32_radio_bench_gain_code(lastRx.gain_index,&gainCode);
    e32_radio_bench_readback_t readback={};
    const esp_err_t readbackError=e32_radio_bench_readback(&readback);
    line("OK DIAG RFCAL valid=%u code=%04x lo=%lx fi=%lu fq=%lu flags=%08lx err=%d\n",
      unsigned(gainCodeValid),unsigned(gainCode),(unsigned long)readback.lo_control,
      (unsigned long)readback.filter_i,(unsigned long)readback.filter_q,
      (unsigned long)readback.calibration_flags,int(readbackError));
    line("OK DIAG RFM debug=%08lx mode=%08lx\n",
      (unsigned long)lastRx.bench_debug_word,(unsigned long)lastRx.bench_mode_word);
    line("OK DIAG ADCPOWER mean_adc2=%lu max_adc2=%lu max_raw=%lu\n",
      (unsigned long)lastRx.bench_power_mean_adc2,(unsigned long)lastRx.bench_power_max_adc2,
      (unsigned long)lastRx.bench_power_max_raw);
#endif
    uint16_t rfGain,bbGain,attenuation;e32_tx_radio_power(&rfGain,&bbGain,&attenuation);
    line("OK DIAG TXRF rf=%u bb=%u attenuation=%u\n",(unsigned)rfGain,(unsigned)bbGain,(unsigned)attenuation);
    line("OK DIAG PDMFULL cells=%lu writes=%lu late=%lu maxlate=%lu missed=%lu\n",
        (unsigned long)lastTx.pdm_cells,(unsigned long)lastTx.pdm_writes,
        (unsigned long)lastTx.pdm_late_cells,(unsigned long)lastTx.pdm_max_late_cycles,
        (unsigned long)lastTx.pdm_missed_cells);
    line("OK DIAG PDM_MODE pdm=%lu pwm=%lu fallback=%lu\n",
        (unsigned long)lastTx.hybrid_pdm_samples,(unsigned long)lastTx.hybrid_pwm_samples,
        (unsigned long)lastTx.hybrid_fallbacks);
    line("OK DIAG FLOW grants=%lu maxstep=%lu ready=%lu deferred=%lu\n",
        (unsigned long)lastTxWire.grants,(unsigned long)lastTxWire.maxCreditStep,
        (unsigned long)lastTxWire.readySignals,(unsigned long)lastTxWire.creditDeferrals);
    line("OK DIAG END\n");
}
void command(char *text) {
    char *save=nullptr;const char *name=strtok_r(text," \t",&save);if(!name)return;
    const char *value=strtok_r(nullptr," \t",&save);
    if(!value && !strcmp(name,"S3INFO")) {s3info();return;}
    if(value && !strcmp(name,"REGFLOW") && !strcmp(value,"0") && !strtok_r(nullptr," \t",&save)) {
        beginTx(0,true,true,2);return;
    }
    if(value && !strcmp(name,"DRYFLOW") && !strcmp(value,"0") && !strtok_r(nullptr," \t",&save)) {
        beginTx(0,true,true,true);return;
    }
    if(!value && !strcmp(name,"STATUS")) {println("OK STATUS CB_FM_STEREO 4");return;}
    if(!value && !strcmp(name,"CAPS")) {println("OK CAPS PCM12");println("OK PCM FLOW");println("OK RXBLEND 1");return;}
    if(!value && !strcmp(name,"CAPABILITIES?")) {
        println("OK CAPABILITIES RX=2.4 TX=2.4");return;
    }
    if(!value && !strcmp(name,"STOP")) {receiveRequested=false;stopRx();e32_radio_idle();println("OK STOP");return;}
    if(!value && !strcmp(name,"DIAG")) {diagnostics();return;}
#if CB13_BENCH_IQ
    if(!value && !strcmp(name,"IQ")) {
        uint32_t count,next;
        const int16_t *data=e32_rx_bench_iq(&count,&next);
        line("OK IQ4 %lu %lu\n",(unsigned long)count,(unsigned long)next);
        writeBytes(data,size_t(count)*4u);return;
    }
#endif
#if CB13_BENCH_GAIN
    if(!strcmp(name,"GAIN")&&value) {e32_radio_set_rx_gain(atoi(value));println("OK GAIN");return;}
#endif
#if CB13_BENCH_IQ
    if(!strcmp(name,"WIRETEST")&&value) {benchWirePattern=atoi(value)!=0;println("OK WIRETEST");return;}
    if(!strcmp(name,"RAWARM")&&!value) {
        receiveRequested=false;stopRx();
        if(e32_rx_start(frequency,fine,profile)!=ESP_OK) {println("ERR RX_RF");return;}
        benchRawArmed=true;println("OK RAWARM");return;
    }
    if(!strcmp(name,"RAWADC")&&value) {
        receiveRequested=false;
        const unsigned n=unsigned(atoi(value));
        if(n<256||n>E32_ADC_BENCH_MAX_SAMPLES) {println("ERR RAWADC_COUNT");return;}
        if(!benchRawArmed && e32_rx_start(frequency,fine,profile)!=ESP_OK) {println("ERR RX_RF");return;}
        e32_adc_bench_stats_t captured={};
        const esp_err_t error=e32_adc_bench_capture(n,&captured);
        if(!benchRawArmed) {e32_rx_stop();e32_radio_idle();}
        if(error!=ESP_OK) {
            line("ERR RAWADC %d ctrl=%08lx status=%08lx restore=%lu bad=%lu\n",int(error),
              (unsigned long)captured.control,(unsigned long)captured.status,
              (unsigned long)captured.restored,(unsigned long)captured.bad_index);return;
        }
        const size_t bytes=captured.samples*sizeof(uint32_t);
        const uint32_t crc=esp_rom_crc32_le(0,reinterpret_cast<const uint8_t*>(captured.raw),bytes);
        line("OK RAWADC n=%lu bytes=%lu crc=%08lx cycles=%lu restore=%lu ni=%ld nq=%ld np=%lu nr=%lu dt=%lu ne=%lu\n",
          (unsigned long)captured.samples,(unsigned long)bytes,(unsigned long)crc,
          (unsigned long)captured.capture_cycles,(unsigned long)captured.restored,
          (long)captured.native_i,(long)captured.native_q,(unsigned long)captured.native_power,
          (unsigned long)captured.native_ready,(unsigned long)captured.trigger_delta_cycles,
          (unsigned long)captured.native_done_at_raw_end);
        writeBytes(captured.raw,bytes);flush();return;
    }
    if(!strcmp(name,"CALMODE")&&value) {e32_radio_bench_reinitialize(atoi(value)!=0);println("OK CALMODE");return;}
    if(!strcmp(name,"HWAGC")&&value) {e32_radio_bench_hardware_agc(atoi(value)!=0);println("OK HWAGC");return;}
    if(!strcmp(name,"PWRAGC")&&value) {e32_rx_bench_power_agc(atoi(value)!=0);println("OK PWRAGC");return;}
    if(!strcmp(name,"IF")&&value) {println(e32_radio_bench_if(unsigned(atoi(value)))?"OK IF":"ERR IF");return;}
    if(!strcmp(name,"WINDOW")&&value) {println(e32_rx_bench_window(unsigned(atoi(value)))?"OK WINDOW":"ERR WINDOW");return;}
    if(!strcmp(name,"TIMING")&&!value) {
        receiveRequested=false;
        if(e32_rx_start(frequency,fine,profile)!=ESP_OK) {println("ERR RX_RF");return;}
        e32_rx_bench_timing_t probes[4]={};
        const esp_err_t error=e32_rx_bench_timing(probes);
        e32_rx_stop();e32_radio_idle();
        if(error!=ESP_OK) {println("ERR TIMING");return;}
        for(const auto &p:probes)line("OK TIMING n=%lu min=%lu mean=%lu max=%lu tout=%lu\n",
          (unsigned long)p.n,(unsigned long)p.min_cycles,(unsigned long)p.mean_cycles,
          (unsigned long)p.max_cycles,(unsigned long)p.timeouts);
        return;
    }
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
    uint32_t selected;
    if(!parseUnsigned(value,selected)) {println("ERR FREQUENCY");return;}
    if(selected>=1 && selected<=13)selected=(2407u+5u*selected)*1000000u+312500u;
    if(selected<MinFrequency||selected>MaxFrequency) {println("ERR FREQUENCY");return;}
    const char *mode=strtok_r(nullptr," \t",&save);unsigned chosen=3;
    for(unsigned n=0;n<3;++n)if(mode&&!strcmp(mode,ProfileNames[n]))chosen=n;
    if(chosen==3) {println("ERR MODE");return;}
    const char *offset=strtok_r(nullptr," \t",&save);int32_t selectedFine=0;
    if((offset&&!parseFine(offset,selectedFine))||strtok_r(nullptr," \t",&save)) {println("ERR FINE");return;}
    e32_rx_pcm_set_blend(-1);
    frequency=selected;profile=chosen;fine=selectedFine;pcmRx=receivePcm;receiveRequested=true;
}
} // namespace

extern "C" void cb_fm_stereo_run() {
    if(!initializeUart() || !e32_tx_init())for(;;)delay(1000);
    vectorPassed=e32_pcm_tx_dsp::simdSelfTest();
    rxVectorPassed=s3_rx_simd_selftest();
    plannerPassed=verifyPdm();
    s3_ulp_begin();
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
            pendingControl=control.push(readByte(),now);
        } else if(control.partial()) continue;
        else if(receiveRequested) startRx();
        else delay(1);
    }
}
