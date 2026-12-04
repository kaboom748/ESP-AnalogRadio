#include "c5_v39.h"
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
static_assert(pcm12::FlowStartupFrames*pcm12::MpxPerFrame <
              C5_TX_RING_SAMPLES+pcm12::IngressFrames*pcm12::MpxPerFrame,
              "HP prefill must fit combined ingress and MPX buffers");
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
bool v39LaunchFailed=false;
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
uint32_t txMaxIdleCycles=0,txMaxByteGapCycles=0;
uint32_t txFirstByteCycles=0,txLastPacketCycles=0,txMaxPacketGapCycles=0;
uint32_t txPacketGaps20ms=0,txMinLeadBeforePacket=UINT32_MAX,txStartPackets=0;
uint32_t txMaxCreditGapCycles=0,txMaxUartFifo=0;
uint32_t txCreditHeartbeats=0,txCreditChanges=0;
bool txLoopActive=false,txDrainRequested=false,txStartupFallback=false;
const char *txEndReason="NONE";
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
    char data[1024];va_list args;va_start(args,format);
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
    const uint32_t now=cycles();
    if(pcmTx && txReceived) {
        const uint32_t gap=now-txLastCycles;
        if(gap>txMaxByteGapCycles)txMaxByteGapCycles=gap;
    }
    if(!txReceived)txFirstByteCycles=now;
    ++tx.received;txReceived=true;txLastCycles=now;
    if(pcmTx) {
        const uint32_t previous=pcmIngress.write;
        pcmIngress.push(byte);
        if(pcmIngress.write!=previous) {
            if(previous) {
                const uint32_t gap=now-txLastPacketCycles;
                if(gap>txMaxPacketGapCycles)txMaxPacketGapCycles=gap;
                if(gap>=CpuHz/1000u*20u)++txPacketGaps20ms;
            }
            txLastPacketCycles=now;
            if(txLoopActive) {
                // Cached LP completion, so this is an upper bound on actual lead.
                const uint32_t lead=pcm12::audioLead(previous,c5_tx_pcm_played());
                if(lead<txMinLeadBeforePacket)txMinLeadBeforePacket=lead;
            }
        }
        return;
    }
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
    if(!pcmIngress.flow || !pcmIngress.ready || txDrainRequested)return;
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
    if(pcmIngress.granted) {
        const uint32_t gap=now-pcmIngress.lastGrant;
        if(gap>txMaxCreditGapCycles)txMaxCreditGapCycles=gap;
    }
    if(limit==pcmIngress.granted)++txCreditHeartbeats;else ++txCreditChanges;
    pcmIngress.granted=limit;pcmIngress.lastGrant=now;
}
void IRAM_ATTR pumpTx(void *) {
    // EOS is irrevocable. Let the already committed real samples drain;
    // do not ingest/render a new stream or publish credit after EOS.
    if(txDrainRequested)return;
    const bool refilling=pcmTx && c5_tx_pcm_refilling();
    if(pcmTx) {
        // One FIFO-level query, bounded block read. During refill this is
        // the only transport work before the next committed LP slice.
        const unsigned available=uart_ll_get_rxfifo_len(&UART0);
        if(available>txMaxUartFifo)txMaxUartFifo=available;
        if(available && c5_tx_pcm_pump_budget()>=PcmUartBudget) {
            uint8_t bytes[16];
            const unsigned n=available<sizeof(bytes)?available:sizeof(bytes);
            uart_ll_read_rxfifo(&UART0,bytes,n);
            for(unsigned i=0;i<n;++i)txByte(bytes[i]);
        }
        if(pcmIngress.error!=pcm12::TxError::None){c5_tx_stop();return;}
        if(!refilling) {
            // DSP runs independently of LP commits. Catch up in a bounded
            // four-sample slice only when the HP MPX reserve is small.
            const unsigned work=c5_tx_queued_samples()<1024u?4u:1u;
            for(unsigned i=0;i<work && pcmIngress.read!=pcmIngress.write &&
                c5_tx_free_samples() && c5_tx_pcm_pump_budget()>=PcmDspBudget;++i)
                renderPcmTx(true);
            if(pcmIngress.flow && c5_tx_pcm_pump_budget()>=PcmCreditBudget)publishPcmCredit();
        }
    } else if(uart_ll_get_rxfifo_len(&UART0)) {
        uint8_t byte;uart_ll_read_rxfifo(&UART0,&byte,1);txByte(byte);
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
    const uint32_t idle=cycles()-txLastCycles;
    if(pcmTx && idle>txMaxIdleCycles)txMaxIdleCycles=idle;
    if(idle>=CpuHz/1000u*InputTimeoutMs) {
        if(pcmTx && pcmIngress.flow) {
            // Silence is also the existing implicit PTT release. Don't cut
            // the RF while substantial real audio is still buffered. If the
            // host resumes in time, keep streaming with the original DSP.
            const uint32_t lead=pcm12::audioLead(pcmIngress.write,c5_tx_pcm_played());
            if(pcmIngress.read!=pcmIngress.write || lead>pcm12::FlowDrainLeadSamples)return;
            // All complete packets rendered; tell LP to drain its remaining
            // commands. No synthetic samples or repeated NCO frames.
            txEndReason="UART_IDLE_DRAIN";
            txDrainRequested=true;
            c5_tx_finish();
            return;
        }
        if(pcmTx)txEndReason="UART_IDLE";
        c5_tx_stop();
    }
}
void finishTx() {
    txLoopActive=false;
    const bool lpStopped=!pcmTx || c5_v39_stop();
    const volatile v39_shared_t *q=c5_v39_control();
    c5_tx_stop();c5_tx_get_stats(&lastTx);lastTxWire=tx;
    lastTxMod=pcmTx?"PDM16_SYNC_BENCH":"LEGACY_DISABLED";
    const char *fault=pcmTx?(!lpStopped?"LP_STOP_TIMEOUT":v39LaunchFailed?"LP_PRODUCER_START":q->fault?"LP_PRODUCER_FAULT":nullptr):nullptr;
    if(!fault)fault=c5_tx_fault();
    if(fault)txEndReason="FAULT";
    else if(lastTx.lp_test_done)txEndReason="TEST_LIMIT";
    transmitting=false;flushRx();
    // Compact diagnostic on the same ERR text channel as genuine RF faults.
    // LP_TEST_DONE is the deliberate test stop, NOT LP_EDGE_LATE or UNDERRUN.
    // Do not transmit extra bytes while RF is active.
    const char *report=fault;
    if(pcmTx && !report)report=lastTx.lp_test_done?"LP_TEST_DONE":
        (lastTx.lp_stats_valid?"LP_TEST_END":"LP_TEST_NO_START");
    if(report) {
        if(pcmTx) {
            const uint32_t hz=lastTx.lp_run_cycles ? (uint32_t)((uint64_t(lastTx.lp_frames)*CpuHz)/lastTx.lp_run_cycles) : 0;
            const uint32_t produced=q->rendered;
            // LP binary unchanged: its diagnostic sum is still uint32_t.
            // Report 0 (unavailable) if a wrap cannot be ruled out.
            const bool meanValid=produced && (uint64_t(produced)*q->max_render_cycles<=UINT32_MAX);
            const uint32_t mean=meanValid?q->render_total/produced:0;
#if C5_V47_RF_TEST
            line("ERR %s | V47 st=%lu n=%lu r=%lu q=%lu u=%lu l=%lu d=%lu e=%lu f=%lu v=%u\n",
                report,(unsigned long)lastTx.hp_rf_test_stage,(unsigned long)lastTx.lp_frames,
                (unsigned long)hz,(unsigned long)lastTx.lp_min_pending,(unsigned long)lastTx.lp_underruns,
                (unsigned long)lastTx.pdm_late_edges,
                (unsigned long)((uint64_t(lastTx.pdm_max_late_cycles)*1000u+120u)/240u),
                (unsigned long)lastTx.lp_edges,(unsigned long)q->fault,
                lastTx.lp_stats_valid&&lpStopped?1u:0u);
#else
            line("ERR %s | n=%lu r=%lu pr=%lu q=%lu u=%lu l=%lu d=%lu e=%lu a=%lu mb=%lu rx=%lu ip=%lu iz=%lu f=%lu v=%u fc=%ld\n",
                report,(unsigned long)lastTx.lp_frames,(unsigned long)hz,
                (unsigned long)produced,(unsigned long)lastTx.lp_min_pending,
                (unsigned long)lastTx.lp_underruns,(unsigned long)lastTx.pdm_late_edges,
                (unsigned long)((uint64_t(lastTx.pdm_max_late_cycles)*1000u+120u)/240u),
                (unsigned long)lastTx.lp_edges,(unsigned long)mean,(unsigned long)q->max_render_cycles,
                (unsigned long)q->rx_peak,(unsigned long)q->min_ingress,(unsigned long)q->empty_ingress,(unsigned long)q->fault,
                lastTx.lp_stats_valid&&lpStopped?1u:0u,(long)(lastTx.hp_fault_cell==UINT32_MAX?-1:(int32_t)lastTx.hp_fault_cell));
#endif
        } else line("ERR %s\n",report);
        flush(); // finish the complete ERR line before the next protocol message
        const int64_t until=esp_timer_get_time()+120000;
        do {flushRx();delay(0);}while(esp_timer_get_time()<until);
    }
    if(pcmTx) {
        line("OK V47 LP packets=%lu bytes=%lu peak=%lu trap=%lu pc=%08lx irq=%lu/%lu loop=%lu\n",
            (unsigned long)q->packets,(unsigned long)q->bytes,(unsigned long)q->ingress_peak,
            (unsigned long)q->trap,(unsigned long)q->trap_pc,(unsigned long)q->irq_mie,
            (unsigned long)q->irq_mstatus,(unsigned long)q->max_loop_cycles);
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
    txMaxIdleCycles=txMaxByteGapCycles=0;txEndReason="NONE";
    txFirstByteCycles=txLastPacketCycles=txMaxPacketGapCycles=0;
    txPacketGaps20ms=txStartPackets=txMaxCreditGapCycles=txMaxUartFifo=0;
    txCreditHeartbeats=txCreditChanges=0;
    txMinLeadBeforePacket=UINT32_MAX;
    txLoopActive=txDrainRequested=txStartupFallback=false;
    static const uint8_t boundary[pcm12::RxFrameSize]={};
    writeBytes(boundary,pcmTx?sizeof(boundary):Frame);flush();
    flushRx();transmitting=true;txArmedAt=esp_timer_get_time();txLastReady=0;txLastCycles=cycles();
    v39LaunchFailed=false;
    if(pcmTx && !c5_v39_prepare(flow,c5_tx_v39_ingress(),UART_FIFO_REG(0),UART_STATUS_REG(0),UART_INT_RAW_REG(0),UART_INT_CLR_REG(0)
#if C5_V4_TX_COMPENSATION
                              , frequency
#endif
    )) {
        v39LaunchFailed=true;finishTx();return;
    }
}
void pollTx() {
    if(pcmTx){
        // Only LP accesses UART0 until STOPPED. HP watches prefill and starts RF.
        const volatile v39_shared_t *q=c5_v39_control();
        if(q->state==V39_DONE){finishTx();return;}
        const volatile v43_ring_t *hot=c5_v43_ring();
        const uint32_t pending=hot->head;
        const uint32_t packets=q->packets;
        const uint64_t elapsed=esp_timer_get_time()-txArmedAt;
        const bool flow=pcmIngress.flow;
        // 56 complete packets = 168 ms of real audio; fallback for older hosts.
        if((pending>=1536u || (hot->eos&&pending)) && (!flow || packets>=56u || elapsed>=350000u || hot->eos)){
            txLoopActive=true;c5_tx_run(pumpTx,nullptr);finishTx();return;
        }
        if(hot->eos&&!pending){finishTx();return;}
        if(elapsed>2000000u){v39LaunchFailed=true;finishTx();return;}
        return;
    }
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
    const uint32_t tick=cycles();
    const uint32_t idle=tick-txLastCycles;
    const bool flow=pcmTx && pcmIngress.flow;
    const bool enoughForStart=c5_tx_queued_samples()>=StartLevel;
    const bool prefillOk=!flow || pcm12::flowStartupReady(pcmIngress.write,
        (tick-txFirstByteCycles)/(CpuHz/1000u),idle/(CpuHz/1000u));
    if(enoughForStart && prefillOk) {
        txStartPackets=pcmTx?pcmIngress.write:0u;
        txStartupFallback=flow && txStartPackets<pcm12::FlowStartupFrames;
        txLoopActive=true;
        flush();c5_tx_run(pumpTx,nullptr);finishTx();return;
    }
    if(pcmTx && txReceived && idle>txMaxIdleCycles)txMaxIdleCycles=idle;
    if((!txReceived && now-txArmedAt>=ArmTimeoutMs*1000u) ||
       (txReceived && idle>=CpuHz/1000u*InputTimeoutMs)) {
        if(pcmTx)txEndReason=txReceived?"UART_IDLE_BEFORE_START":"ARM_TIMEOUT";
        finishTx();
    }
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
        // Retain legacy HTML handshake; PCM12 is always pure fixed-cell PDM in V41.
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
