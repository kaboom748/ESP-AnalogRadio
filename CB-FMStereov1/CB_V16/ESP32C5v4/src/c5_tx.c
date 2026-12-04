/* SPDX-License-Identifier: GPL-3.0-or-later
 * CB13's centered native-NCO pulse-area FM at120000 MPX/s, CPU240MHz.
 * Adapted from ESP-AnalogRadio CB_FM_STEREOv13 fm_tx.h. Maintaining its
 * pulse-area modulation avoids adding a120kHz frequency ZOH's high-MPX
 * attenuation to the19k pilot, stereo subcarrier and57k RDS signal.
 */
#include "c5_tx.h"
#include "c5_tx_radio.h"
#include "c5_v39.h"
#include "c5_v41_density.h"
#include "c5_v47_rf_test.h"
#include "c5_v48_center.h"
#include "c5_v48_sync_bench.h"

#if C5_TX_V18_REFERENCE || C5_V47_RF_TEST || C5_V48_CENTER_X2 != 19u || V39_CELLS != 16u
#error "SYNC BENCH requires PCM12 PDM16 at K9.5; legacy RF tests are not synchronous"
#endif
#include "c5_hybrid_plan.h"
#include "c5_pdm8_plan.h"
#include "c5_bands.h"
#include <string.h>
#include "esp_attr.h"
#include "esp_cpu.h"
#include "riscv/rv_utils.h"

#if !CONFIG_IDF_TARGET_ESP32C5 || CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ != 240 || CONFIG_PM_ENABLE
#error "Native CB13 TX requires ESP32-C5 at fixed240MHz"
#endif
#define CPU_HZ 240000000u
#define SAMPLE_CYCLES (CPU_HZ/C5_TX_PCM_HZ)
#define RING_MASK (C5_TX_RING_SAMPLES-1u)
#define REARM_GUARD_CYCLES 336
#define MAX_CATCHUP_SAMPLES 8u
#define MIN_PULSE_CYCLES 96
#define MPX_MIN_PULSE_CYCLES 64
#define TONE_WRITE_CYCLES 48
#define EXIT_CYCLES 336
#define MAX_PULSE_CYCLES ((int32_t)(SAMPLE_CYCLES*51u/100u))
#define FM_DEVIATION_HZ 75000LL
#ifndef C5_TX_DEFAULT_HYBRID
#define C5_TX_DEFAULT_HYBRID 1
#endif
#define MPX_AREA_BITS 9u
#define MPX_AREA_SCALE (1u << MPX_AREA_BITS)
#define PDM_EDGE_GUARD 48u
#define PDM_LATE_LIMIT 80u
#define PDM_RECOVERY_SAMPLES 32u
#define PDM_CELL_CYCLES C5_HYBRID_CELL_CYCLES
#define MPX_SLOPE_BITS 10u
#define MPX_SLOPE_ROUND (1 << (MPX_SLOPE_BITS - 1u))
#define MPX_AREA_DENOMINATOR ((int64_t)C5_TX_NCO_STEP_HZ_X2 * C5_TX_MPX_Q4_FULL_SCALE)
#define MPX_AREA_SLOPE ((SAMPLE_CYCLES * MPX_AREA_SCALE * 2 * FM_DEVIATION_HZ * (1LL << MPX_SLOPE_BITS) + \
                         MPX_AREA_DENOMINATOR / 2) / MPX_AREA_DENOMINATOR)

_Static_assert(CPU_HZ%C5_TX_PCM_HZ==0,"Exact MPX clock required");
_Static_assert(SAMPLE_CYCLES==C5_HYBRID_FRAME_CYCLES && MPX_AREA_BITS==C5_HYBRID_AREA_BITS,
               "Timing and phase units must match the hybrid planner");
_Static_assert((C5_TX_RING_SAMPLES&RING_MASK)==0,"Power-of-two PCM ring");
_Static_assert(MPX_AREA_SLOPE * C5_TX_MPX_Q4_FULL_SCALE + MPX_SLOPE_ROUND <= INT32_MAX,
               "MPX-to-area product must fit the fast signed 32-bit multiply");
_Static_assert((uint64_t)MIN_PULSE_CYCLES << (MPX_AREA_BITS + 16) <= UINT32_MAX,
               "Small-pulse probability must fit an unsigned 32-bit multiply");
_Static_assert(MPX_MIN_PULSE_CYCLES > TONE_WRITE_CYCLES && MPX_MIN_PULSE_CYCLES <= MIN_PULSE_CYCLES,
               "Short MPX pulse must allow the tone write and fit the probability bound");

typedef struct {uint16_t nearest_k;int16_t pulse_cycles;} mpx_level_t;
static DRAM_ATTR mpx_level_t levels[256];
static DRAM_ATTR __attribute__((aligned(4))) union {
    uint8_t legacy[C5_TX_RING_SAMPLES];
    int16_t mpx_q4[C5_TX_RING_SAMPLES];
} pcm_ring;
_Static_assert(sizeof(pcm_ring)>=64u*360u,"V39 ingress storage");
void *c5_tx_v39_ingress(void){return &pcm_ring;}
static DRAM_ATTR c5_tx_stats_t counters;
static volatile uint32_t write_head,read_tail;
static volatile bool armed,running,end_seen;
static bool initialized,protected_stream,pcm12_mode,lp_refilling;
static const char *last_fault;
static int32_t phase_debt;
static bool hybrid_enabled=C5_TX_DEFAULT_HYBRID!=0,previous_pdm;
static uint32_t pdm_recovery;
static uint32_t pulse_random;
static uint32_t pump_deadline;
static unsigned last_k;

static inline __attribute__((always_inline)) uint32_t cycles(void){return esp_cpu_get_cycle_count();}
static inline __attribute__((always_inline)) void fence(void){asm volatile("fence rw,rw":::"memory");}
static inline __attribute__((always_inline)) uint32_t magnitude(int32_t x){return x<0?(uint32_t)-x:(uint32_t)x;}

bool c5_tx_init(void) {
    if(initialized)return true;
    const int64_t denominator=127LL*C5_TX_NCO_STEP_HZ_X2;
    for(unsigned b=0;b<256u;++b) {
        const int32_t sample=(int8_t)b;
        const int64_t scaled=(int64_t)sample*2*FM_DEVIATION_HZ*65536LL;
        const int32_t q=C5_TX_NCO_CARRIER_CODE*65536+
            (int32_t)((scaled+(scaled>=0?denominator/2:-denominator/2))/denominator);
        const int32_t nearest=(q+32768)>>16;
        const int32_t area=(q-nearest*65536)*(int32_t)SAMPLE_CYCLES;
        levels[b]=(mpx_level_t){(uint16_t)nearest,(int16_t)((area+(area>=0?32768:-32768))/65536)};
    }
    initialized=true;return true;
}

static bool start_tx(uint64_t carrier_hz,uint8_t apwr,bool pcm12) {
    if(armed || running || !c5_tx_frequency_valid(carrier_hz) || apwr>191u)return false;
    // Strict bench build: no legacy mode with sequential coarse writes.
    if(!pcm12)return false;
    if(!c5_tx_init())return false;
#if !C5_V47_RF_TEST && !C5_TX_V18_REFERENCE
    if(pcm12){
        if(!c5_tx_radio_prepare_shifted(carrier_hz,apwr,C5_V48_CENTER_X2))return false;
    }else
#endif
    if(!c5_tx_radio_prepare(carrier_hz,apwr))return false;
    memset(&counters,0,sizeof(counters));counters.min_queue=C5_TX_RING_SAMPLES;counters.hp_fault_cell=UINT32_MAX;
    write_head=read_tail=0;phase_debt=0;last_k=UINT32_MAX;
    previous_pdm=false;pdm_recovery=0;
    pulse_random=cycles()|1u;
    end_seen=false;protected_stream=false;lp_refilling=false;last_fault=NULL;pcm12_mode=pcm12;armed=true;return true;
}
bool c5_tx_start(uint64_t carrier_hz,uint8_t apwr){return start_tx(carrier_hz,apwr,false);}
bool c5_tx_start_pcm(uint64_t carrier_hz,uint8_t apwr){return start_tx(carrier_hz,apwr,true);}

bool c5_tx_set_hybrid(bool enabled) {
    if(armed || running)return false;
    hybrid_enabled=enabled;
    return true;
}
bool c5_tx_hybrid_enabled(void){return hybrid_enabled;}

size_t IRAM_ATTR c5_tx_queued_samples(void){return write_head-read_tail;}
size_t IRAM_ATTR c5_tx_free_samples(void){return C5_TX_RING_SAMPLES-(write_head-read_tail);}
bool IRAM_ATTR c5_tx_is_active(void){return armed;}
const char *c5_tx_fault(void){return last_fault;}
void IRAM_ATTR c5_tx_set_protected(bool value){protected_stream=value;}

bool IRAM_ATTR c5_tx_stage(uint16_t offset,uint8_t sample) {
    if(pcm12_mode || !armed || end_seen || offset>=c5_tx_free_samples())return false;
    pcm_ring.legacy[(write_head+offset)&RING_MASK]=sample==0x80u?0:sample;return true;
}
bool IRAM_ATTR c5_tx_commit(size_t count) {
    if(!armed || end_seen || count>c5_tx_free_samples())return false;
    fence();write_head+=(uint32_t)count;
    const uint32_t queued=write_head-read_tail;
    if(queued>counters.max_queue)counters.max_queue=queued;
    return true;
}
size_t IRAM_ATTR c5_tx_feed(const uint8_t *samples,size_t count) {
    if(pcm12_mode || !samples || !armed || end_seen)return 0;
    const size_t available=c5_tx_free_samples(),accepted=count<available?count:available;
    for(size_t n=0;n<accepted;++n)pcm_ring.legacy[(write_head+n)&RING_MASK]=samples[n]==0x80u?0:samples[n];
    if(accepted<count)counters.ring_drops+=(uint32_t)(count-accepted);
    (void)c5_tx_commit(accepted);return accepted;
}
bool IRAM_ATTR c5_tx_enqueue_mpx_q4(int16_t sample) {
    if (!pcm12_mode || !armed || end_seen) return false;
    const uint32_t head = write_head;
    const uint32_t queued = head - read_tail;
    if (queued >= C5_TX_RING_SAMPLES) {
        ++counters.ring_drops;
        return false;
    }
    if (sample > C5_TX_MPX_Q4_FULL_SCALE) sample = C5_TX_MPX_Q4_FULL_SCALE;
    if (sample < -C5_TX_MPX_Q4_FULL_SCALE) sample = -C5_TX_MPX_Q4_FULL_SCALE;
    // The mixer runs on the same core, inside the RF loop's own pump.
    pcm_ring.mpx_q4[head & RING_MASK] = sample;
    write_head = head + 1;
    if (queued + 1 > counters.max_queue) counters.max_queue = queued + 1;
    return true;
}
uint32_t IRAM_ATTR c5_tx_pcm_played(void){
    /* V39 PCM credits are owned by LP; this is the final HP play cursor. */
    return pcm12_mode ? read_tail : 0u;
}
uint32_t IRAM_ATTR c5_tx_pcm_pump_budget(void) {
    if(!running || pcm12_mode)return UINT32_MAX;
    const int32_t remaining=(int32_t)(pump_deadline-cycles());
    return remaining>0?(uint32_t)remaining:0;
}
bool IRAM_ATTR c5_tx_pcm_refilling(void){return lp_refilling;}
void IRAM_ATTR c5_tx_finish(void){end_seen=true;}
void IRAM_ATTR c5_tx_stop(void) {
    armed=false;
    /* A streaming callback must never invoke slow calibration/PHY cleanup. */
    if(!running)c5_tx_radio_release();
}
void c5_tx_get_stats(c5_tx_stats_t *stats){if(stats)*stats=counters;}

static inline __attribute__((always_inline)) void wait_until(uint32_t deadline,void (*pump)(void*),void *user) {
    pump_deadline=deadline;
    while(armed && (int32_t)(cycles()-deadline)<0)pump(user);
}

/* Give the UART/mixer the whole available plateau, then reserve its last
 * cycles for polling the edge. All differences are wrap-safe slot times. */
static inline __attribute__((always_inline)) void wait_edge(uint32_t edge,void (*pump)(void*),void *user) {
    const uint32_t service_end=edge-PDM_EDGE_GUARD;
    if((int32_t)(service_end-cycles())>0)wait_until(service_end,pump,user);
    while(armed && (int32_t)(cycles()-edge)<0){}
}

static inline __attribute__((always_inline)) int32_t clamp_debt(int32_t area,unsigned fraction_bits) {
    const int32_t limit=(int32_t)(SAMPLE_CYCLES<<fraction_bits);
    if(area>limit)return limit;
    if(area<-limit)return -limit;
    return area;
}

static inline __attribute__((always_inline)) bool emit_minimum_pulse(uint32_t width,uint32_t minimum_area) {
    uint32_t random=pulse_random;
    random^=random<<13;
    random^=random>>17;
    random^=random<<5;
    pulse_random=random;
    return (random&0xffffu)*minimum_area<(width<<16);
}

static inline __attribute__((always_inline)) void emit_level(unsigned nearest_k,int32_t target,
    unsigned fraction_bits,uint32_t deadline,void (*pump)(void*),void *user) {
    if(last_k!=nearest_k){c5_tx_radio_write_k(nearest_k);last_k=nearest_k;}
    int32_t area=target+phase_debt;
    const bool up=area>=0;
    /* A large change of base can briefly reverse the sign of the residual.
     * Carry that correction forward at the rails of the +/-75 kHz plan. */
    if(fraction_bits && hybrid_enabled &&
       ((nearest_k==C5_TX_NCO_CARRIER_CODE+2u && up) ||
        (nearest_k==C5_TX_NCO_CARRIER_CODE-2u && !up))) {
        phase_debt=clamp_debt(area,fraction_bits);
        return;
    }
    const uint32_t magnitude_area=magnitude(area);
    const int32_t minimum=fraction_bits?MPX_MIN_PULSE_CYCLES:MIN_PULSE_CYCLES;
    const uint32_t minimum_area=(uint32_t)minimum<<fraction_bits;
    int32_t width;
    // Small corrections alternate between zero and the shortest usable
    // pulse. Randomize that decision to break patterns coherent with the
    // stereo pilot. Subtract only the correction actually emitted below.
    if(magnitude_area<minimum_area)
        width=magnitude_area && emit_minimum_pulse(magnitude_area,minimum_area)?minimum:0;
    else width=(magnitude_area+((1u<<fraction_bits)/2u))>>fraction_bits;
    if(width>=minimum) {
        if(width>MAX_PULSE_CYCLES)width=MAX_PULSE_CYCLES;
        const uint32_t start=deadline-(SAMPLE_CYCLES+(uint32_t)width)/2u;
        wait_until(start,pump,user);
        if(!armed)return;
        const int32_t room=(int32_t)(deadline-cycles())-EXIT_CYCLES-TONE_WRITE_CYCLES;
        if(width>room)width=room;
        if(width>=minimum) {
            c5_tx_radio_write_k((unsigned)((int)nearest_k+(up?1:-1)));
            const uint32_t pulse_start=cycles();
            const uint32_t stop=pulse_start+(uint32_t)(width-TONE_WRITE_CYCLES);
            /* A long centered pulse near 50% also offers time for TXFLOW
             * credits. Keep the reference and short-pulse paths as before. */
            if(fraction_bits && hybrid_enabled && width>=720) {
                wait_edge(stop,pump,user);
                if(!armed)return;
            } else while((int32_t)(cycles()-stop)<0){}
            c5_tx_radio_write_k(nearest_k);
            const int32_t actual=(int32_t)((cycles()-pulse_start)<<fraction_bits);
            area+=up?-actual:actual;
        }
    }
    phase_debt=clamp_debt(area,fraction_bits);
}

static void IRAM_ATTR emit_mpx(uint8_t sample,uint32_t deadline,void (*pump)(void*),void *user) {
    const mpx_level_t level=levels[sample];
    emit_level(level.nearest_k,level.pulse_cycles,0,deadline,pump,user);
}

static inline __attribute__((always_inline)) bool pdm_edge_late(uint32_t now,uint32_t edge) {
    const int32_t late=(int32_t)(now-edge);
    if(late>(int32_t)counters.pdm_max_late_cycles)counters.pdm_max_late_cycles=(uint32_t)late;
    if(late<=(int32_t)PDM_LATE_LIMIT)return false;
    ++counters.pdm_late_edges;
    return true;
}

static inline __attribute__((always_inline)) void pdm_recover(void) {
    ++counters.pdm_timing_fallbacks;
    pdm_recovery=PDM_RECOVERY_SAMPLES;
    previous_pdm=false;
}

/* Every admitted plan begins and ends at nearest. Two one-cell pulses,
 * separated by a long plateau, are the only additional register writes. */
static bool IRAM_ATTR emit_hybrid(unsigned nearest,int32_t target,uint32_t deadline,
                                 void (*pump)(void*),void *user) {
    const uint32_t slot_start=deadline-SAMPLE_CYCLES;
    if(last_k!=nearest) {
        const unsigned old=last_k;
        c5_tx_radio_write_k(nearest);
        last_k=nearest;
        /* While preparing the new sample the NCO still held the old base.
         * Timestamp after the same register sequence on every transition. */
        const int32_t elapsed=(int32_t)(cycles()-slot_start);
        if(old!=UINT32_MAX && elapsed>0 && elapsed<(int32_t)SAMPLE_CYCLES) {
            const int32_t missed=((int32_t)nearest-(int32_t)old)*elapsed*(int32_t)MPX_AREA_SCALE;
            phase_debt=clamp_debt(phase_debt+missed,MPX_AREA_BITS);
        }
    }
    if(pdm_recovery) {
        --pdm_recovery;
        return false;
    }
    uint8_t mask=0;
    if(!c5_hybrid_plan(target,phase_debt,previous_pdm,&mask))return false;
    const uint32_t first=slot_start+(mask&0x02u?1u:2u)*PDM_CELL_CYCLES;
    const uint32_t second=slot_start+(mask&0x20u?5u:6u)*PDM_CELL_CYCLES;
    const int direction=target>0?1:-1;
    const unsigned neighbor=(unsigned)((int)nearest+direction);
    uint32_t held=0;
    previous_pdm=true;
    for(unsigned pulse=0;pulse<2;++pulse) {
        const uint32_t rise=pulse?second:first;
        const uint32_t fall=rise+PDM_CELL_CYCLES;
        wait_edge(rise,pump,user);
        if(!armed)return true;
        const uint32_t before_rise=cycles();
        if(pdm_edge_late(before_rise,rise)) {
            pdm_recover();
            /* No pulse yet: the centered PWM can still use this slot.
             * After a partial plan, settle its measured area exactly once. */
            if(!pulse)return false;
            break;
        }
        c5_tx_radio_write_k(neighbor);
        const uint32_t applied=cycles();
        while((int32_t)(cycles()-fall)<0){}
        const uint32_t before_fall=cycles();
        c5_tx_radio_write_k(nearest);
        held+=cycles()-applied;
        if(pdm_edge_late(before_fall,fall)){pdm_recover();break;}
    }
    phase_debt=clamp_debt(phase_debt+target-direction*(int32_t)(held*MPX_AREA_SCALE),MPX_AREA_BITS);
    ++counters.pdm_samples;
    return true;
}

/* V43: LP is producer and owns UART/DSP. HP owns every RF store.
 * No pump, UART or DSP between RF stores.
 * The 8 KiB plan ring and hot mailbox are in internal HP DRAM.
 */
#ifndef C5_LP_TEST_SECONDS
#define C5_LP_TEST_SECONDS 0u // V44: no automatic duration limit
#endif
_Static_assert(C5_LP_TEST_SECONDS<=12u,"optional short diagnostic test only");
static DRAM_ATTR c5_lp_code_t hp_codes[C5_LP_NCO_CODES];
// Both fine fields are changed by the same single 32-bit MMIO store.
// No coarse or gate writes are permitted in the active PCM12 cell loop.
static inline __attribute__((always_inline)) void hp_write_fraction(uint32_t fraction){
    const uintptr_t rf=0x600a0000u;
    asm volatile("sw %0,1064(%1)\n\tfence iorw,iorw"
        : : "r"(fraction),"r"(rf) : "memory");
}
static void IRAM_ATTR emit_mpx_target(int32_t target,uint32_t deadline,void (*pump)(void*),void *user);
#if C5_TX_V18_REFERENCE
static void IRAM_ATTR hp_reference_no_pump(void *user){(void)user;}
#endif
static __attribute__((noinline)) void IRAM_ATTR c5_tx_run_hp_pdm(void) {
    volatile v39_shared_t *const q=c5_v39_control();
    volatile v43_ring_t *const hot=c5_v43_ring();
    volatile const uint32_t *const plans=hot->plans;
    if(q->state!=V39_LIVE){last_fault="LP_PRODUCER_START";armed=false;return;}
#if !C5_TX_V18_REFERENCE
    c5_tx_radio_copy_codes(hp_codes,C5_LP_NCO_CODES);
#endif
    if(!c5_tx_radio_key()){last_fault="TX_RF";armed=false;return;}
    const uint32_t launch=cycles()+24000u;uint32_t edge=launch;
    uint32_t consumed=0,head=hot->head,min_pending=V39_CAP,late_count=0,max_late=0,edges=0;
    uint32_t underrun=0,fault_cell=UINT32_MAX;
    unsigned last=9u; // K9 is already staged with the TX clock disabled.
    int32_t pdm_debt=0;
#if C5_V47_RF_TEST
    unsigned test_stage=0;
    uint32_t next_stage=V47_STAGE_FRAMES;
    uint32_t fixed_plan=v47_stage_plan(0);
#endif
    while(armed){
        if(!(consumed&15u)||consumed==head){
            fence();hot->tail=consumed;head=hot->head;fence();
            if(hot->done){last_fault="LP_PRODUCER_FAULT";break;}
            if(head-consumed<min_pending)min_pending=head-consumed;
        }
        if(consumed==head && hot->eos){fence();head=hot->head;fence();}
        if(consumed==head){if(!hot->eos){last_fault="HP_PDM_UNDERRUN";++underrun;}break;}
        if(head-consumed>V39_CAP){last_fault="HP_PDM_QUEUE";break;}
        const uint32_t received_plan=plans[consumed&V39_MASK];
        if((received_plan>>V41_DEMAND_BITS)<6u || (received_plan>>V41_DEMAND_BITS)>9u ||
           (received_plan&V41_DEMAND_MASK)>V39_STEP){last_fault="HP_PDM_CODE";break;}
#if C5_V47_RF_TEST
        // Keep actual LP UART/DSP and ring consumption identical to normal.
        // Only the RF demand is replaced with a known, stationary pattern.
        if(consumed==next_stage){
            ++test_stage;next_stage+=V47_STAGE_FRAMES;
            fixed_plan=v47_stage_plan(test_stage);pdm_debt=0;
        }
        const uint32_t plan=fixed_plan;
#elif C5_TX_V18_REFERENCE
        const uint32_t plan=received_plan;
#else
        // Keep LP descriptor and DSP unchanged; remap only the physical NCO.
        const uint32_t plan=v48_sync_bench_plan(received_plan);
#endif
        const unsigned base=plan>>V41_DEMAND_BITS;
        const uint32_t demand=plan&V41_DEMAND_MASK;
#if C5_TX_V18_REFERENCE
        // Restore V18's original centered PDM/PWM and measured area correction.
        // LP continues to supply the exact signed area, not the raw PCM.
        const int32_t target=((int32_t)base-C5_TX_NCO_CARRIER_CODE)*V39_STEP+(int32_t)demand;
        uint32_t now=cycles();
        if((int32_t)(now-edge)>=(int32_t)SAMPLE_CYCLES){
            last_fault="HP_REF_FRAME_LATE";armed=false;break;
        }
        while((int32_t)(cycles()-edge)<0){}
        emit_mpx_target(target,edge+SAMPLE_CYCLES,hp_reference_no_pump,NULL);
        edge+=SAMPLE_CYCLES;
        // A small boundary delay is handled by the original phase correction.
        // The next iteration stops if a whole frame has been missed.
#else
        if(base<8u || base>10u || demand>V39_STEP){
            last_fault="HP_SYNC_RANGE";armed=false;break;
        }
        const uint32_t low_fraction=hp_codes[base].fraction;
        const uint32_t high_fraction=hp_codes[base+1u].fraction;
        // Only the two shared-register values are loaded for this frame.
#pragma GCC unroll 1
        for(unsigned cell=0;cell<V39_CELLS;++cell){
            const bool high=v41_cell(&pdm_debt,demand);const unsigned k=base+(unsigned)high;
            if(k!=last){
                const uint32_t f=high?high_fraction:low_fraction;
                uint32_t now;do{now=cycles();}while((int32_t)(now-edge)<0);
                const uint32_t late=now-edge;
                // Do not collapse missed cells into a burst of RF writes.
                if(late>=SAMPLE_CYCLES/V39_CELLS){if(late>max_late)max_late=late;++late_count;fault_cell=cell;last_fault="HP_EDGE_LATE";armed=false;break;}
                hp_write_fraction(f);
                last=k;++edges;
                if(late>max_late)max_late=late;
                if(late>60u)++late_count;
                // Width proxy omitted: no previous-edge accounting on RF path.
            }else{while((int32_t)(cycles()-edge)<0){}}
            edge+=SAMPLE_CYCLES/V39_CELLS;
        }
#endif
        if(!armed)break;
        ++consumed;
#if C5_V47_RF_TEST
        if(consumed>=V47_STAGE_COUNT*V47_STAGE_FRAMES){counters.lp_test_done=true;break;}
#endif
#if C5_LP_TEST_SECONDS>0
        if(consumed>=C5_TX_PCM_HZ*C5_LP_TEST_SECONDS){counters.lp_test_done=true;break;}
#endif
    }
    // Wait out last completed cell before disabling RF, but never wait on fault.
    if(!last_fault)while((int32_t)(cycles()-edge)<0){}
    const uint32_t elapsed_low=cycles()-launch;
    c5_tx_radio_off();read_tail=consumed;fence();hot->tail=consumed;fence();q->tail=consumed;fence();
    // Restore the elapsed counter across 32-bit mcycle wraps, only after RF off.
    // Absolute frame deadlines guarantee that the elapsed time is close to
    // consumed * SAMPLE_CYCLES, including an incomplete final frame on fault.
    const int64_t nominal=(int64_t)consumed*SAMPLE_CYCLES;
    const int64_t actual=nominal+(int32_t)(elapsed_low-(uint32_t)nominal);
    const uint64_t elapsed=actual>0?(uint64_t)actual:0u;
    counters.samples=consumed;
#if !C5_TX_V18_REFERENCE
    counters.pdm_samples=consumed;
    counters.pdm_late_edges=late_count;counters.pdm_max_late_cycles=max_late;
#endif
    counters.lp_frames=consumed;counters.lp_run_cycles=elapsed;
    counters.lp_min_pending=min_pending;counters.lp_underruns=underrun;
    counters.lp_edges=edges;counters.lp_late_pdm=counters.pdm_late_edges;

    counters.hp_fault_cell=fault_cell;
#if C5_V47_RF_TEST
    counters.hp_rf_test_stage=test_stage+1u;
#endif
    counters.lp_width_error_cycles=0; // not measured in V43
    counters.lp_stats_valid=true;
}

static void IRAM_ATTR emit_mpx_target(int32_t target,uint32_t deadline,void (*pump)(void*),void *user) {
    const int32_t step=SAMPLE_CYCLES*MPX_AREA_SCALE;
    // At 75 kHz the nearest code can be two 39,062.5 Hz steps from center.
    const uint32_t distance=magnitude(target);
    const int32_t steps=distance>(uint32_t)(3*step/2)?2:
                        distance>(uint32_t)(step/2)?1:0;
    const int32_t offset=target<0?-steps:steps;
    const unsigned nearest=(unsigned)(C5_TX_NCO_CARRIER_CODE+offset);
    const int32_t residual=target-offset*step;
    if(hybrid_enabled && emit_hybrid(nearest,residual,deadline,pump,user))return;
    previous_pdm=false;
    ++counters.pwm_samples;
    emit_level(nearest,residual,MPX_AREA_BITS,deadline,pump,user);
}

static void IRAM_ATTR emit_mpx_q4(int16_t sample,uint32_t deadline,void (*pump)(void*),void *user) {
    const int32_t target=((int32_t)sample*(int32_t)MPX_AREA_SLOPE+MPX_SLOPE_ROUND)>>MPX_SLOPE_BITS;
    emit_mpx_target(target,deadline,pump,user);
}

void IRAM_ATTR c5_tx_run(void (*pump)(void*),void *user) {
    if(!armed || running || !pump)return;
    const uint32_t pending=write_head-read_tail;
    if(!pcm12_mode && pending<C5_TX_START_LEVEL && !end_seen)return;
    if(!pcm12_mode && !pending){armed=false;c5_tx_radio_release();return;}
    running=true;
    const unsigned irq_state=RV_CLEAR_CSR(mstatus,MSTATUS_MIE);
    if(pcm12_mode) {
        c5_tx_run_hp_pdm();
        RV_SET_CSR(mstatus,irq_state&MSTATUS_MIE);
        running=false;armed=false;
        c5_tx_radio_release();
        return;
    }
    const uint32_t startup=cycles();
    if(!c5_tx_radio_key()) {
        last_fault="TX_RF";armed=false;
    }
    counters.startup_cycles=cycles()-startup;
    uint32_t deadline=cycles()+SAMPLE_CYCLES;
    while(armed) {
        uint32_t consume=1u;
        const uint32_t now=cycles();
        const int32_t boundary_late=(int32_t)(now-(deadline-SAMPLE_CYCLES));
        if(boundary_late>0 && (uint32_t)boundary_late>counters.max_late_cycles)
            counters.max_late_cycles=(uint32_t)boundary_late;
        if(boundary_late>(int32_t)(SAMPLE_CYCLES/4u))++counters.late_slots;
        while((int32_t)(deadline-now)<REARM_GUARD_CYCLES) {
            if(consume>=MAX_CATCHUP_SAMPLES){last_fault="TX_TIMING";armed=false;break;}
            ++consume;deadline+=SAMPLE_CYCLES;
        }
        if(!armed)break;
        const uint32_t queued=write_head-read_tail;
        if(queued<counters.min_queue)counters.min_queue=queued;
        if(consume>1u)counters.timer_skips+=consume-1u;
        uint8_t sample=0;
        int16_t sample_q4=0;
        if(queued>=consume){
            const uint32_t offset=(read_tail+consume-1u)&RING_MASK;
            if(pcm12_mode){sample_q4=pcm_ring.mpx_q4[offset];counters.pcm_tail_underruns=0;}
            else sample=pcm_ring.legacy[offset];
            read_tail+=consume;
        }
        else {
            if(end_seen)break;
            ++counters.underruns;++counters.zero_samples;
            if(pcm12_mode)++counters.pcm_tail_underruns;
            if(protected_stream){last_fault="TX_UNDERRUN";armed=false;break;}
        }
        if(pcm12_mode)emit_mpx_q4(sample_q4,deadline,pump,user);
        else emit_mpx(sample,deadline,pump,user);
        ++counters.samples;
        wait_until(deadline,pump,user);
        deadline+=SAMPLE_CYCLES;
    }
    c5_tx_radio_off();
    RV_SET_CSR(mstatus,irq_state&MSTATUS_MIE);
    running=false;armed=false;
    c5_tx_radio_release();
}
