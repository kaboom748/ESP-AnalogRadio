/* SPDX-License-Identifier: GPL-3.0-or-later
 * FULL PDM10, C6: LP owns UART and pilot/RDS, HP owns stereo FIR and RF.
 * One-frame lookahead: the FIR for the next MPX sample is computed in
 * seven two-tap slices between the ten current PDM cell deadlines.
 */
#include "c6_pdm10.h"
#include "c6_pdm10_dsp.h"
#include "c6_pdm10_math.h"
#include "c6_tx_radio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
using namespace c6_pdm10_dsp;
static_assert(C6_PDM_CELLS==10u,"Ten-stage FIR pipeline requires PDM10");
static_assert(sizeof(c6_pdm_ring_t)==8208,"8 KiB ring plus mailbox");
static DRAM_ATTR c6_tx_nco_words_t codes[16];
static DRAM_ATTR State dsp;
static inline __attribute__((always_inline)) uint32_t tick(){return esp_cpu_get_cycle_count();}
static inline __attribute__((always_inline)) void acquire(){asm volatile("fence r,r":::"memory");}
static inline __attribute__((always_inline)) void release(){asm volatile("fence rw,w":::"memory");}
struct Plan {unsigned base;uint32_t demand;c6_tx_nco_words_t lo,hi;};
static inline __attribute__((always_inline)) void plan(Plan &p,int32_t t,unsigned center){
    p.base=c6_pdm_base(t,center);p.demand=c6_pdm_demand(t);
    p.lo=codes[p.base];p.hi=codes[p.base+1u];
}
// EXACT C6 original write order: Fraction, then both coarse words if needed.
// Sentinel coarse==5 means all three writes at every transition. In-group
// center K9 uses the original same-coarse optimization. NOT C5 addresses.
static inline __attribute__((always_inline)) void write_words(const c6_tx_nco_words_t &w,bool all){
    const uintptr_t rf=0x600a0000u;
    if(all)asm volatile("sw %0,1068(%3)\n\tsw %1,1056(%3)\n\tsw %2,1060(%3)\n\tfence iorw,iorw"
        ::"r"(w.fraction),"r"(w.primary),"r"(w.secondary),"r"(rf):"memory");
    else asm volatile("sw %0,1068(%1)\n\tfence iorw,iorw"::"r"(w.fraction),"r"(rf):"memory");
}
extern "C" const char *IRAM_ATTR c6_pdm10_run(unsigned center,c6_tx_stats_t *stats){
    volatile c6_pdm_ring_t *const hot=c6_pdm_ring();
    volatile const c6_pdm_input_t *const frames=hot->frames;
    uint32_t head=hot->head;acquire();
    if(hot->done)return "LP_PRODUCER_FAULT";
    if(!head||head>C6_PDM_CAP)return "HP_PDM_QUEUE";
    for(unsigned i=0;i<32u;++i)dsp.history[i]={0,0};
    dsp.at=0;dsp.phase=10;
    Work work;
    begin(dsp,work,frames[0]);
    for(unsigned i=0;i<7u;++i)two_taps(work);
    const int32_t first=c6_pdm_target(finish(work));
    const uint32_t key_start=tick();
    if(!c6_tx_radio_key())return "TX_RF";
    unsigned coarse=c6_tx_radio_copy_codes(codes);
    stats->startup_cycles=tick()-key_start;
    Plan current,next;
    plan(current,first,center);
    const uint32_t launch=tick()+16000u; // 100 us, common absolute deadline
    uint32_t edge=launch,consumed=0,edges=0,late_edges=0,max_late=0,minq=head,maxq=head,under=0;
    unsigned frac=0,last=UINT32_MAX,fault_cell=UINT32_MAX;
    int32_t debt=0;
    uint32_t next_index=1u,hold_frames=0;
    const char *fault=nullptr;
    while(true){
        bool next_ready=false;
        int32_t target=0;
        // Compact ten-cell loop, not a callback into UART/DSP. All operations
        // for the next MPX frame happen after a current cell's RF front.
#pragma GCC unroll 1
        for(unsigned cell=0;cell<10u;++cell){
            const uint32_t period=c6_pdm_period(&frac);
            const bool high=c6_pdm_weighted_cell(&debt,current.demand,period);
            const unsigned k=current.base+(unsigned)high;
            const bool changed=k!=last;
            // Preload words and coarse comparison BEFORE the wait.
            c6_tx_nco_words_t w=high?current.hi:current.lo;
            asm volatile("" : "+r"(w.fraction),"+r"(w.primary),"+r"(w.secondary) :: "memory");
            const unsigned c=k>>2;
            const bool all=c!=coarse;
            uint32_t now;do{now=tick();}while((int32_t)(now-edge)<0);
            const uint32_t late=now-edge;
            if(late>=period){if(late>max_late)max_late=late;fault_cell=cell;fault="HP_EDGE_LATE";if(changed)++late_edges;break;}
            if(changed){
                write_words(w,all);
                if(coarse!=5u)coarse=c;
                last=k;++edges;
                if(late>max_late)max_late=late;
                if(late>40u)++late_edges; // 250 ns diagnostic, not an abort threshold
            }
            edge+=period;
            // Pipeline the exact original C6 interpolation for frame n+1.
            if(cell==0u){
                if(next_index==head){head=hot->head;acquire();}
                if(head-next_index>C6_PDM_CAP){fault="HP_PDM_QUEUE";fault_cell=cell;break;}
                next_ready=next_index!=head;
                if(next_ready)begin(dsp,work,frames[next_index&C6_PDM_MASK]);
            }else if(cell<8u){
                if(next_ready)two_taps(work);
            }else if(cell==8u){
                if(next_ready)target=c6_pdm_target(finish(work));
            }else{
                if(next_ready)plan(next,target,center);
                // Tail is only published after the slot has been copied;
                // max lag 15 frames, no LP SRAM traffic on the RF path.
                if(!(next_index&15u)||!next_ready){
                    release();hot->tail=next_index;
                    head=hot->head;acquire();
                    const uint32_t lead=head-next_index;
                    if(lead>C6_PDM_CAP){fault="HP_PDM_QUEUE";fault_cell=cell;break;}
                    if(lead<minq)minq=lead;if(lead>maxq)maxq=lead;
                    if(hot->done){fault="LP_PRODUCER_FAULT";fault_cell=cell;break;}
                }
            }
        }
        if(fault)break;
        consumed=next_index;
        if(!next_ready){
            // A packet can arrive after cell 0, too late to start the FIR for
            // this frame. Recheck before aborting. If available now, replay
            // exactly one current plan while preparing the next real sample.
            // No input sample is skipped; no prolonged concealment if empty.
            head=hot->head;acquire();
            if(hot->done){fault="LP_PRODUCER_FAULT";break;}
            if(head-consumed>C6_PDM_CAP){fault="HP_PDM_QUEUE";break;}
            if(head!=consumed){++hold_frames;continue;}
            if(!hot->eos){fault="HP_PDM_UNDERRUN";++under;}
            break;
        }
        current=next;++next_index;
    }
    if(!fault)while((int32_t)(tick()-edge)<0){}
    const uint32_t elapsed32=tick()-launch;
    c6_tx_radio_off();
    release();if((int32_t)(consumed-hot->tail)>=0)hot->tail=consumed;release();
    // Reconstruct the elapsed mcycle counter across 32-bit wraps after RF off.
    const int64_t nominal=((int64_t)consumed+hold_frames)*4000/3;
    const int64_t actual=nominal+(int32_t)(elapsed32-(uint32_t)nominal);
    stats->samples=consumed;stats->min_queue=minq;stats->max_queue=maxq;stats->underruns=under;
    stats->pdm_edges=edges;stats->pdm_late=late_edges;stats->pdm_max_late=max_late;
    stats->pdm_fault_cell=fault_cell;stats->pdm_hold_frames=hold_frames;stats->pdm_run_cycles=actual>0?(uint64_t)actual:0u;
    return fault;
}
