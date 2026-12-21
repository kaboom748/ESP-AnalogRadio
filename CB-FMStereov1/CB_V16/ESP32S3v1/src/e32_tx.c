/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-S3 PCM12: full PDM with all plans prepared on Core 0.
 * Core 1 runs the dedicated Fraction-only RF deadline loop. Legacy TX is disabled.
 */
#include "e32_tx.h"
#include "e32_pcm_worker.h"
#include "e32_pdm20.h"
#include "e32_dram_cursor.h"
#include "e32_tx_radio.h"
#include <string.h>
#include "esp_attr.h"
#include "esp_cpu.h"
#include "arduino_runtime.h"

#if !CONFIG_IDF_TARGET_ESP32S3 || F_CPU != 240000000L || CONFIG_PM_ENABLE
#error "Native CB13 TX requires ESP32 at fixed240MHz"
#endif
#define CPU_HZ 240000000u
#define SAMPLE_CYCLES (CPU_HZ/E32_TX_PCM_HZ)
#define RING_MASK (E32_TX_RING_SAMPLES-1u)
#define REARM_GUARD_CYCLES 336
#define MAX_CATCHUP_SAMPLES 8u
#define MIN_PULSE_CYCLES 96
/* Account for the second NCO write in the pulse budget. */
#define TONE_WRITE_CYCLES 64
#define EXIT_CYCLES 336
#define MAX_PULSE_CYCLES 1020
#define LEGACY_FM_DEVIATION_HZ 75000LL /* inactive MPX8 compatibility table only */
#define PDM_CELL_CYCLES E32_PDM_CELL_CYCLES
#define PLAN_RING_MASK (E32_TX_PLAN_SAMPLES-1u)
#define PLAN_TAIL_BATCH 8u
#define PDM_EDGE_RESERVE 48

_Static_assert(CPU_HZ/E32_TX_PCM_HZ==2000 && CPU_HZ%E32_TX_PCM_HZ==0, "Exact MPX clock required");
_Static_assert(PDM_CELL_CYCLES*E32_PDM_CELLS+E32_PDM_CELL_REMAINDER==SAMPLE_CYCLES, "Exact PDM grid");
_Static_assert((E32_TX_PLAN_SAMPLES & PLAN_RING_MASK)==0, "Power-of-two plan ring");
_Static_assert(E32_PDM_MIN_CODE==8u && E32_PDM_MAX_CODE==11u &&
               E32_PDM_CARRIER==9u, "SYNC PCM12 RF code range");
_Static_assert((E32_PDM_MIN_CODE>>2)==(E32_PDM_MAX_CODE>>2), "Fixed coarse group required");
_Static_assert(sizeof(e32_nco_words_t)==16, "RF word table stride");
_Static_assert(E32_TX_MPX_Q4_FULL_SCALE==E32_PDM_INPUT_FULL_SCALE &&
               E32_TX_NCO_STEP_HZ_X2==78125 &&
               E32_PDM_INPUT_FULL_SCALE*E32_PDM_SAMPLE_SCALE*2u==E32_PDM_DEN*3u,
               "SYNC PDM scale: 1.5 native steps at full scale");
_Static_assert((E32_TX_RING_SAMPLES&RING_MASK)==0, "Power-of-two PCM ring");

typedef struct {uint16_t nearest_k;int16_t pulse_q16;} mpx_level_t;
static DRAM_ATTR mpx_level_t levels[256];
static DRAM_ATTR union {
    uint8_t legacy[E32_TX_RING_SAMPLES];
    uint32_t plans[E32_TX_PLAN_SAMPLES];
} pcm_ring;
static DRAM_ATTR e32_tx_stats_t counters;
static DRAM_ATTR volatile uint32_t write_head,read_tail,armed,end_seen;
static bool initialized,protected_stream,pcm12_mode,running,using_worker,last_used_worker;
static const char *last_fault;
static int32_t phase_debt;
static DRAM_ATTR uint32_t plan_residue;
static DRAM_ATTR uint32_t pulse_random;
static uint32_t pump_deadline;
static unsigned last_k;

static inline __attribute__((always_inline)) uint32_t cycles(void){return esp_cpu_get_cycle_count();}
static inline __attribute__((always_inline)) uint32_t load(const volatile uint32_t *slot){return e32_dram_load(slot);}
static inline __attribute__((always_inline)) void store(volatile uint32_t *slot,uint32_t value){e32_dram_store(slot,value);}
static inline __attribute__((always_inline)) uint32_t magnitude(int32_t x){return x<0?(uint32_t)-x:(uint32_t)x;}

bool e32_tx_init(void) {
    if(initialized)return true;
    const int64_t denominator=127LL*E32_TX_NCO_STEP_HZ_X2;
    for(unsigned b=0;b<256u;++b) {
        const int32_t sample=(int8_t)b;
        const int64_t scaled=(int64_t)sample*2*LEGACY_FM_DEVIATION_HZ*65536LL;
        const int32_t q=E32_TX_NCO_CARRIER_CODE*65536+
            (int32_t)((scaled+(scaled>=0?denominator/2:-denominator/2))/denominator);
        const int32_t nearest=(q+32768)>>16;
        levels[b]=(mpx_level_t){(uint16_t)nearest,(int16_t)(q-nearest*65536)};
    }
    initialized=true;return true;
}

// DRYFLOW follows the real producer and deadline loop, but all NCO writes
// go to a volatile DRAM word. It never calls PHY setup, key, or cleanup.
static DRAM_ATTR volatile uint32_t dry_destination;
static DRAM_ATTR bool dry,regtest;
static DRAM_ATTR e32_nco_words_t dry_table[12];
static bool start_tx(uint32_t carrier_hz,uint8_t apwr,bool pcm12,bool offline) {
    if(!pcm12 || load(&armed) || running || apwr>191u || carrier_hz<2401000000u || carrier_hz>2482500000u)return false;
    if(!e32_tx_init())return false;
    dry=offline;regtest=false;
    if(dry) {
        for(unsigned k=8;k<=11;++k)dry_table[k].fraction=(k&3u)*5u;
    } else if(!e32_tx_radio_prepare_shifted(carrier_hz,apwr,E32_PCM_NCO_CENTER_X2))return false;
    memset(&counters,0,sizeof(counters));counters.min_queue=pcm12?E32_TX_PLAN_SAMPLES:E32_TX_RING_SAMPLES;
    counters.pdm_fault_cell=-1;plan_residue=E32_PDM_RESIDUE_INIT;
    store(&write_head,0);store(&read_tail,0);phase_debt=0;last_k=UINT32_MAX;
    pulse_random=cycles()|1u;
    store(&end_seen,0);protected_stream=false;pcm12_mode=pcm12;last_fault=NULL;last_used_worker=false;
    store(&armed,1);return true;
}
bool e32_tx_start(uint32_t carrier_hz,uint8_t apwr){(void)carrier_hz;(void)apwr;return false;}
bool e32_tx_start_pcm(uint32_t carrier_hz,uint8_t apwr){return start_tx(carrier_hz,apwr,true,false);}
bool s3_reg_start(void){
    if(!start_tx(2442312500u,191,true,false))return false;
    regtest=true;
    if(s3_check_muted_path()) return true;
    e32_tx_stop();
    return false;
}
bool s3_dry_start(void){return start_tx(2442312500u,0,true,true);}

size_t IRAM_ATTR e32_tx_queued_samples(void){return load(&write_head)-load(&read_tail);}
size_t IRAM_ATTR e32_tx_free_samples(void){return (pcm12_mode?E32_TX_PLAN_SAMPLES:E32_TX_RING_SAMPLES)-(load(&write_head)-load(&read_tail));}
bool IRAM_ATTR e32_tx_is_active(void){return load(&armed)!=0;}
bool IRAM_ATTR e32_tx_uses_worker(void){return using_worker;}
bool e32_tx_last_used_worker(void){return last_used_worker;}
const char *e32_tx_fault(void){return last_fault;}
void IRAM_ATTR e32_tx_set_protected(bool value){protected_stream=value;}

bool IRAM_ATTR e32_tx_stage(uint16_t offset,uint8_t sample) {
    if(pcm12_mode || !load(&armed) || load(&end_seen) || offset>=e32_tx_free_samples())return false;
    pcm_ring.legacy[(load(&write_head)+offset)&RING_MASK]=sample==0x80u?0:sample;return true;
}
bool IRAM_ATTR e32_tx_commit(size_t count) {
    if(pcm12_mode || !load(&armed) || load(&end_seen) || count>e32_tx_free_samples())return false;
    const uint32_t next=load(&write_head)+(uint32_t)count;
    store(&write_head,next);
    const uint32_t queued=next-load(&read_tail);
    if(queued>counters.max_queue)counters.max_queue=queued;
    return true;
}
size_t IRAM_ATTR e32_tx_feed(const uint8_t *samples,size_t count) {
    if(pcm12_mode || !samples || !load(&armed) || load(&end_seen))return 0;
    const size_t available=e32_tx_free_samples(),accepted=count<available?count:available;
    const uint32_t head=load(&write_head);
    for(size_t n=0;n<accepted;++n)pcm_ring.legacy[(head+n)&RING_MASK]=samples[n]==0x80u?0:samples[n];
    if(accepted<count)counters.ring_drops+=(uint32_t)(count-accepted);
    (void)e32_tx_commit(accepted);return accepted;
}
bool IRAM_ATTR e32_tx_enqueue_mpx_q4(int16_t sample) {
    if (!pcm12_mode || !load(&armed) || load(&end_seen)) return false;
    const uint32_t position = load(&write_head);
    const uint32_t queued = position - load(&read_tail);
    if (queued >= E32_TX_PLAN_SAMPLES) {
        ++counters.ring_drops;
        return false;
    }
    pcm_ring.plans[position & PLAN_RING_MASK] = e32_pdm_plan(sample, &plan_residue);
    // Publish the complete mask to the RF core only after writing the ring slot.
    store(&write_head, position + 1);
    if (queued + 1 > counters.max_queue) counters.max_queue = queued + 1;
    return true;
}
uint32_t IRAM_ATTR e32_tx_pcm_played(void){return pcm12_mode?load(&read_tail):0;}
uint32_t IRAM_ATTR e32_tx_pcm_pump_budget(void) {
    if(!running || pcm12_mode)return UINT32_MAX;
    const int32_t remaining=(int32_t)(pump_deadline-cycles());
    const int32_t reserve=pcm12_mode?PDM_EDGE_RESERVE:0;
    return remaining>reserve?(uint32_t)(remaining-reserve):0;
}
void IRAM_ATTR e32_tx_finish(void){store(&end_seen,1);}
void IRAM_ATTR e32_tx_stop(void) {
    store(&armed,0);
    /* A streaming callback must never invoke slow calibration/PHY cleanup. */
    if(!running&&!dry)e32_tx_radio_release();
}
void e32_tx_get_stats(e32_tx_stats_t *stats){if(stats)*stats=counters;}

static inline __attribute__((always_inline)) void wait_until(uint32_t deadline,void (*pump)(void*),void *user) {
    pump_deadline=deadline;
    while(load(&armed) && (int32_t)(cycles()-deadline)<0)pump(user);
}

static inline __attribute__((always_inline)) bool emit_minimum_pulse(uint32_t area, uint32_t minimum_area) {
    uint32_t random=pulse_random;
    random^=random<<13;
    random^=random>>17;
    random^=random<<5;
    pulse_random=random;
    return (random & 0xffffu) * minimum_area < (area << 16);
}

static inline __attribute__((always_inline)) void emit_level(unsigned nearest_k,int32_t target,
    uint32_t deadline,void (*pump)(void*),void *user) {
    if(last_k!=nearest_k){e32_tx_radio_write_k(nearest_k);last_k=nearest_k;}
    int32_t area=target+phase_debt;
    const bool up=area>=0;
    const uint32_t magnitude_area=magnitude(area);
    const int32_t minimum = MIN_PULSE_CYCLES;
    const uint32_t minimum_area = MIN_PULSE_CYCLES;
    int32_t width;
    // Randomize sub-minimum corrections to break patterns coherent with the
    // stereo pilot. Subtract only the correction actually emitted below.
    if(magnitude_area<minimum_area)
        width=magnitude_area && emit_minimum_pulse(magnitude_area,minimum_area)?minimum:0;
    else width=(int32_t)magnitude_area;
    if(width>=minimum) {
        if(width>MAX_PULSE_CYCLES)width=MAX_PULSE_CYCLES;
        const uint32_t start=deadline-(SAMPLE_CYCLES+(uint32_t)width)/2u;
        wait_until(start,pump,user);
        if(!load(&armed))return;
        const int32_t room=(int32_t)(deadline-cycles())-EXIT_CYCLES-TONE_WRITE_CYCLES;
        if(width>room)width=room;
        if(width>=minimum) {
            e32_tx_radio_write_k((unsigned)((int)nearest_k+(up?1:-1)));
            const uint32_t pulse_start=cycles();
            const uint32_t stop=pulse_start+(uint32_t)(width-TONE_WRITE_CYCLES);
            /* Holding the small centered pulse is the only interval without
             * a UART pump; the FIFO buffers its<4.25us duration. */
            while((int32_t)(cycles()-stop)<0){}
            e32_tx_radio_write_k(nearest_k);
            const int32_t actual=(int32_t)(cycles()-pulse_start);
            area+=up?-actual:actual;
        }
    }
    const int32_t limit=SAMPLE_CYCLES;
    if(area>limit)area=limit;
    else if(area<-limit)area=-limit;
    phase_debt=area;
}

static void IRAM_ATTR emit_mpx(uint8_t sample,uint32_t deadline,void (*pump)(void*),void *user) {
    const mpx_level_t level=levels[sample];
    const int32_t target=(int32_t)level.pulse_q16*(int32_t)SAMPLE_CYCLES;
    emit_level(level.nearest_k,(target+(target>=0?32768:-32768))/65536,deadline,pump,user);
}

/* RF hot path: one common Fraction write, never Tone1/Tone2.
 * The RF word is loaded before waiting. No GPIO/UART access, no SDK call,
 * no DSP or PDM density computation on Core 1. The two MEMW barriers
 * retain the ordered volatile semantics of the original Xtensa backend.
 * Return the software dispatch lateness; this is not analogue RF settling.
 * Fail conservatively at the shortest cell duration (83 cycles in PDM24).
 * Skip the late write and let the caller gate RF.
 */
static inline __attribute__((always_inline)) uint32_t timed_nco(
        uint32_t deadline, const e32_nco_words_t *tone,uintptr_t fine_addr) {
    const uint32_t fraction=tone->fraction;
    uint32_t scratch, late;
    __asm__ volatile(
        "1: rsr.ccount %[scratch]\n\t"
        "sub %[late], %[scratch], %[deadline]\n\t"
        "bltz %[late], 1b\n\t"
        "movi %[scratch], %[cell]\n\t"
        "bgeu %[late], %[scratch], 2f\n\t"
        "memw\n\t"
        "s32i %[fraction], %[fine_addr], 0\n\t"
        "memw\n\t"
        "2:\n\t"
        : [scratch] "=&a"(scratch), [late] "=&a"(late)
        : [deadline] "a"(deadline), [cell] "i"(PDM_CELL_CYCLES),
          [fraction] "a"(fraction), [fine_addr] "a"(fine_addr)
        : "memory");
    return late;
}
static inline __attribute__((always_inline)) void rf_wait(uint32_t deadline) {
    while ((int32_t)(cycles()-deadline)<0) {}
}

/* The V19 did all queue work AFTER the last cell, leaving only one
 * cell for the next first edge. Pipeline the next command instead. Queue
 * checks, prefetch and cursor publication occupy separate parts of the
 * current frame. The penultimate cell is the latest unconditional timing
 * anchor; a final unchanged cell never waits just before the boundary.
 * Preserve the absolute deadline grid; the only RF store is Fraction. */
_Static_assert(E32_PDM_CELLS >= 8, "Pipeline supports 8..24 cells");
static inline __attribute__((always_inline)) bool valid_plan(uint32_t plan) {
    const unsigned base=plan>>E32_PDM_BASE_SHIFT;
    return base>=E32_PDM_MIN_CODE && base<E32_PDM_MAX_CODE &&
        !(plan&~(E32_PDM_MASK|(0xffu<<E32_PDM_BASE_SHIFT)));
}
static void IRAM_ATTR __attribute__((noinline,optimize("O2"))) run_full_pdm(void) {
    const e32_nco_words_t *const words=dry?dry_table:e32_tx_radio_words();
    const uintptr_t dest=dry?(uintptr_t)&dry_destination:E32_TX_FRACTION_REG;
    uint32_t tail=load(&read_tail), head=load(&write_head);
    const uint32_t start_tail=tail;
    uint32_t writes=0, late_edges=0, worst=0, cell=0;
    uint32_t min_queue=head-tail;
    unsigned current=UINT32_MAX;
    uint32_t plan=0, next_plan=0, mask=0;
    unsigned base=0;
    bool next_ready=false;
    /* Initial plan is fully prepared before starting the RF clock. */
    if(head-tail>E32_TX_PLAN_SAMPLES) { last_fault="HP_PDM_QUEUE"; goto done; }
    if(head==tail) {
        if(!load(&end_seen) && load(&armed)) {
            ++counters.underruns; ++counters.pcm_tail_underruns;
            last_fault="HP_PDM_UNDERRUN";
        }
        goto done;
    }
    plan=pcm_ring.plans[tail&PLAN_RING_MASK];
    if(!valid_plan(plan)) { last_fault="HP_PDM_CODE"; goto done; }
    uint32_t deadline=cycles()+SAMPLE_CYCLES;

    /* All invocations use the same scheduled absolute time. Do not sample
     * a new base time after a late edge. No skipped or shortened cells. */
#define PLAY_CELL(anchor) do { \
        const unsigned code=base+(mask&1u); \
        if(code!=current) { \
            const uint32_t late=timed_nco(deadline,&words[code],dest); \
            if(late>worst)worst=late; \
            late_edges+=(late>PDM_EDGE_RESERVE); \
            if(late>=PDM_CELL_CYCLES) { \
                counters.pdm_fault_cell=(int32_t)cell; \
                counters.pdm_missed_cells=late/PDM_CELL_CYCLES; \
                last_fault="HP_EDGE_LATE"; goto done; \
            } \
            current=code; ++writes; \
        } else if(anchor) { rf_wait(deadline); } \
        mask>>=1; deadline+=e32_pdm_cell_cycles(cell); ++cell; \
    } while(0)
#define PLAY_TO(end) do { while(cell<(end)) { PLAY_CELL(false); } } while(0)

    while(true) {
        cell=0;
        base=plan>>E32_PDM_BASE_SHIFT;
        mask=plan&E32_PDM_MASK;
        /* Stop check well away from the end of the frame. */
        PLAY_TO(E32_PDM_CELLS/8u);
        if(!load(&armed))goto done;

        /* Acquire the producer cursor at most once per batch in normal
         * operation. Refresh earlier if it cannot cover the next command. */
        PLAY_TO(E32_PDM_CELLS/4u);
        if(head-tail<=PLAN_TAIL_BATCH || !(tail&(PLAN_TAIL_BATCH-1u))) {
            head=load(&write_head);
            const uint32_t queued=head-tail;
            if(queued>E32_TX_PLAN_SAMPLES) { last_fault="HP_PDM_QUEUE"; goto done; }
            if(queued<min_queue)min_queue=queued;
        }

        /* Read the next slot only after observing its published head. The
         * producer cannot overwrite this slot until its tail is released. */
        PLAY_TO(E32_PDM_CELLS/2u);
        next_ready=head-tail>1u;
        if(next_ready)next_plan=pcm_ring.plans[(tail+1u)&PLAN_RING_MASK];

        PLAY_TO((E32_PDM_CELLS*5u)/8u);
        if(next_ready && !valid_plan(next_plan)) {
            last_fault="HP_PDM_CODE"; goto done;
        }

        /* Publish only already played frames, in a separate service slot.
         * Anchor to the preceding cell in a long constant-code plateau so
         * credits cannot be returned for a frame still on air. */
        PLAY_TO((E32_PDM_CELLS*3u)/4u);
        if(!(tail&(PLAN_TAIL_BATCH-1u))) {
            rf_wait(deadline-e32_pdm_cell_cycles(cell-1u));
            store(&read_tail,tail);
        }
        PLAY_TO(E32_PDM_CELLS-2u);
        PLAY_CELL(true);  /* penultimate cell, even on a plateau */
        PLAY_CELL(false); /* last cell: no artificial wait before boundary */
        ++tail;
        cell=0;
        if(next_ready) {
            plan=next_plan;
            continue;
        }
        /* Rare slow path only. Preserve the V19 final recheck at the
         * next deadline if the queue was nearly empty at prefetch time. */
        head=load(&write_head);
        if(head==tail) {
            rf_wait(deadline);
            head=load(&write_head);
            if(head==tail) {
                min_queue=0;
                if(!load(&end_seen) && load(&armed)) {
                    ++counters.underruns; ++counters.pcm_tail_underruns;
                    last_fault="HP_PDM_UNDERRUN";
                }
                goto done;
            }
        }
        if(head-tail>E32_TX_PLAN_SAMPLES) { last_fault="HP_PDM_QUEUE"; goto done; }
        if(head-tail<min_queue)min_queue=head-tail;
        plan=pcm_ring.plans[tail&PLAN_RING_MASK];
        if(!valid_plan(plan)) { last_fault="HP_PDM_CODE"; goto done; }
    }
#undef PLAY_TO
#undef PLAY_CELL

done:
    store(&armed,0);
    if(!dry)e32_tx_radio_gate_off();
    store(&read_tail,tail);
    const uint32_t frames=tail-start_tail;
    counters.samples=frames;
    counters.pdm_cells=frames*E32_PDM_CELLS+cell;
    counters.pdm_writes=writes;
    counters.pdm_late_cells=late_edges;
    counters.pdm_max_late_cycles=worst;
    counters.max_late_cycles=worst;
    counters.min_queue=min_queue;
    counters.hybrid_pdm_samples=frames;
}

void IRAM_ATTR e32_tx_run(void (*pump)(void*),void *user,void (*produce)(void*)) {
    if(!load(&armed) || running || !pump)return;
    const uint32_t pending=load(&write_head)-load(&read_tail);
    if(pending<E32_TX_START_LEVEL && !load(&end_seen))return;
    if(!pending){store(&armed,0);if(!dry)e32_tx_radio_release();return;}
    running=true;
    const uint32_t startup=cycles();
    if(!dry && !(regtest?s3_check_muted_path():e32_tx_radio_key())) {
        last_fault="TX_RF";store(&armed,0);
    }
    counters.startup_cycles=cycles()-startup;
    /* Native setup above can lock the Wi-Fi CPU. Only enter the protected
     * session afterwards, once the UART/DSP producer is ready. */
    if(load(&armed) && pcm12_mode) {
        e32_stream_record_start();
        last_used_worker=using_worker=e32_pcm_worker_start(produce,user);
        if(!using_worker) {
            last_fault="TX_WORKER";
            store(&armed,0);
        }
    }
    const uint32_t irq_state=using_worker?e32_tx_mask_local():e32_stream_enter();
    if(using_worker && load(&armed)) {
        e32_pcm_worker_go();
        run_full_pdm();
    }
    uint32_t period=SAMPLE_CYCLES;
    uint32_t sample_start=cycles(),deadline=sample_start+period;
    while(!pcm12_mode && load(&armed)) {
        uint32_t consume=1u;
        const uint32_t now=cycles();
        const int32_t boundary_late=(int32_t)(now-sample_start);
        if(boundary_late>0 && (uint32_t)boundary_late>counters.max_late_cycles)
            counters.max_late_cycles=(uint32_t)boundary_late;
        if(boundary_late>(int32_t)(SAMPLE_CYCLES/4u))++counters.late_slots;
        while((int32_t)(deadline-now)<REARM_GUARD_CYCLES) {
            if(consume>=MAX_CATCHUP_SAMPLES){last_fault="TX_TIMING";store(&armed,0);break;}
            ++consume;sample_start=deadline;period=SAMPLE_CYCLES;
            deadline+=period;
        }
        if(!load(&armed))break;
        const uint32_t tail=load(&read_tail);
        const uint32_t queued=load(&write_head)-tail;
        if(queued<counters.min_queue)counters.min_queue=queued;
        if(consume>1u)counters.timer_skips+=consume-1u;
        int16_t sample=0;
        if(queued>=consume) {
            const uint32_t offset=(tail+consume-1u)&RING_MASK;
            sample=pcm_ring.legacy[offset];
            store(&read_tail,tail+consume);
        }
        else {
            if(load(&end_seen))break;
            ++counters.underruns;++counters.zero_samples;
            if(protected_stream){last_fault="TX_UNDERRUN";store(&armed,0);break;}
        }
        emit_mpx((uint8_t)sample,deadline,pump,user);
        ++counters.samples;
        wait_until(deadline,pump,user);
        sample_start=deadline;period=SAMPLE_CYCLES;
        deadline+=period;
    }
    if(!dry)e32_tx_radio_gate_off();
    if(using_worker) {
        e32_pcm_worker_pause();
        const bool rearm_tick=e32_stream_prepare_leave();
        e32_pcm_worker_stop(rearm_tick);
        e32_tx_restore_local(irq_state);
        using_worker=false;
        if(rearm_tick)e32_stream_catchup_ticks();
    } else e32_stream_leave(irq_state);
    if(!dry)e32_tx_radio_off();
    running=false;store(&armed,0);
    if(!dry)e32_tx_radio_release();
}
