/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "c5_v39.h"
#include "c5_v39_blob.h"
#include "esp_cpu.h"
#include <string.h>
#include <stddef.h>
#if C5_V4_TX_COMPENSATION
#include "c5_bands.h"
#endif
_Static_assert(sizeof(v39_shared_t)==132 && offsetof(v39_shared_t,hp_ring_addr)==128,"LP shared ABI");
_Static_assert(offsetof(v39_shared_t,trap)==100 && offsetof(v39_shared_t,fault)==48,"trap ABI");
_Static_assert(V39_CELLS==8u || V39_CELLS==16u,"PDM8/16 only");
_Static_assert(sizeof(c5_v39_blob)<=V39_CTRL-0x50000080u,"LP code/control overlap");
_Static_assert(sizeof(v43_ring_t)==8192u+16u && offsetof(v43_ring_t,done)==12 && offsetof(v43_ring_t,plans)==16,"HP ring ABI");
#define LP_AON_CORE0 0x600B1038u
#define LP_AON_LPBUS 0x600B1048u
#define LP_AON_LPCORE 0x600B1050u
#define LP_PMU_PWR0 0x600B0180u
#define LP_PMU_WAKE 0x600B0184u
#define LP_PMU_TRIGGER 0x600B0188u
#define LP_CLK_CONF 0x600B0400u
#define LP_MEM_SEL (1u<<31)
#define LP_MEM_UPDATE (1u<<30)
#define LP_MEM_STATUS (1u<<29)
#define LP_MEM_IDLE (1u<<28)
#define LP_WAKE_MASK 0xffffu
#define LP_SLEEP_REQ (1u<<31)
#define LP_STALL_EN (1u<<29)
#define LP_RESET_EN (1u<<30)
#define LP_FORCE_STALL (1u<<18)
#define LP_STALL_RDY (1u<<1)
#define LP_WAITI_RDY 1u
#define HP_TIMEOUT 2400000u
static volatile v39_shared_t *const q=(volatile v39_shared_t*)V39_CTRL;
static DRAM_ATTR __attribute__((aligned(16))) v43_ring_t hp_ring;
static bool prepared,triggered,poisoned;
static uint32_t mem_before;
#if C5_V4_TX_COMPENSATION
#if !defined(C5_V4_TX_COMP_FREQUENCY_HZ) || !defined(C5_V4_TX_COMP_I_Q14) || !defined(C5_V4_TX_COMP_Q_Q14)
#error "Set the measured C5 V4 TX frequency and both Q14 carrier coefficients"
#endif
_Static_assert((C5_V4_TX_COMP_FREQUENCY_HZ >= C5_RF_24_TX_MIN_HZ &&
                C5_V4_TX_COMP_FREQUENCY_HZ <= C5_RF_24_TX_MAX_HZ) ||
               (C5_V4_TX_COMP_FREQUENCY_HZ >= C5_RF_5_TX_MIN_HZ &&
                C5_V4_TX_COMP_FREQUENCY_HZ <= C5_RF_5_TX_MAX_HZ), "Unsupported TX calibration frequency");
_Static_assert(C5_V4_TX_COMP_I_Q14 >= 12288 && C5_V4_TX_COMP_I_Q14 <= 18432 &&
               C5_V4_TX_COMP_Q_Q14 >= -4096 && C5_V4_TX_COMP_Q_Q14 <= 4096,
               "TX carrier correction requires in-phase gain 0.75..1.125 and quadrature within +/-0.25");
_Static_assert(INT64_C(1) * C5_V4_TX_COMP_I_Q14 * C5_V4_TX_COMP_I_Q14 +
               INT64_C(1) * C5_V4_TX_COMP_Q_Q14 * C5_V4_TX_COMP_Q_Q14 <= INT64_C(18432) * 18432,
               "TX stereo-carrier gain exceeds 1.125");
enum { DifferenceOffset = 0xe7c, DifferenceLength = 120, CarrierScale = 16384 };
_Static_assert(sizeof(c5_v39_blob) == 4428 &&
               DifferenceOffset + DifferenceLength * 2 <= sizeof(c5_v39_blob), "Unknown TX LP image layout");

static bool known_tx_lp_image(void) {
    // FNV-1a of the stock V39 image. Reject a different blob before applying this layout.
    uint32_t hash = UINT32_C(2166136261);
    for (size_t i = 0; i < sizeof(c5_v39_blob); ++i)
        hash = (hash ^ c5_v39_blob[i]) * UINT32_C(16777619);
    return hash == UINT32_C(0x1169e823);
}

static int32_t stock_difference(unsigned phase) {
    const uint8_t *entry = c5_v39_blob + DifferenceOffset + phase * 2;
    return entry[0] + 256 * ((int32_t)(entry[1] ^ 0x80u) - 128);
}

static void apply_tx_compensation(uint8_t *image) {
    // Signed little-endian L-R carrier entries only. The pilot and RDS tables,
    // multiplex limiter, LP code and the sample deadlines stay the same.
    // At 38 kHz / 120 kHz, an advance of 45 samples gives +90 degrees.
    for (unsigned phase = 0; phase < DifferenceLength; ++phase) {
        const int32_t in_phase = stock_difference(phase);
        const int32_t quadrature = stock_difference((phase + 45) % DifferenceLength);
        const int32_t scaled = C5_V4_TX_COMP_I_Q14 * in_phase + C5_V4_TX_COMP_Q_Q14 * quadrature;
        const uint16_t value = (uint16_t)((scaled + (scaled < 0 ? -CarrierScale / 2 : CarrierScale / 2)) /
                                          CarrierScale);
        uint8_t *entry = image + DifferenceOffset + phase * 2;
        entry[0] = (uint8_t)value;
        entry[1] = (uint8_t)(value >> 8);
    }
}
#endif
static inline __attribute__((always_inline)) void barrier(void){__asm__ volatile("fence iorw,iorw" ::: "memory");}
static inline uint32_t reg_read(uint32_t a){return *(volatile uint32_t *)a;}
static inline void reg_write(uint32_t a,uint32_t v){*(volatile uint32_t *)a=v;}
static inline uint32_t cycles(void){return esp_cpu_get_cycle_count();}
static bool set_mem_mode(bool hp_fast) {
    uint32_t v=reg_read(LP_AON_LPBUS);
    reg_write(LP_AON_LPBUS,(v&~(LP_MEM_SEL|LP_MEM_UPDATE)) | (hp_fast?LP_MEM_SEL:0u) | LP_MEM_UPDATE);
    barrier();
    uint32_t begin=cycles();
    do {
        v=reg_read(LP_AON_LPBUS);
        if((v&LP_MEM_IDLE) && !!(v&LP_MEM_STATUS)==hp_fast)return true;
    } while(cycles()-begin<HP_TIMEOUT);
    return false;
}

volatile v39_shared_t *c5_v39_control(void){return q;}
volatile v43_ring_t *c5_v43_ring(void){return &hp_ring;}
bool c5_v39_prepare(bool flow,void *ingress,uint32_t fifo,uint32_t status,uint32_t raw,uint32_t clr
#if C5_V4_TX_COMPENSATION
                    , uint64_t frequency
#endif
){
    if(poisoned||prepared||triggered||!ingress||((uintptr_t)ingress&3u))return false;
#if C5_V4_TX_COMPENSATION
    const bool compensate = frequency == C5_V4_TX_COMP_FREQUENCY_HZ;
    if(compensate && !known_tx_lp_image())return false;
#endif
    mem_before=reg_read(LP_AON_LPBUS);
    reg_write(LP_CLK_CONF,(reg_read(LP_CLK_CONF)&~(3u<<2))|(2u<<2));barrier();
    if(((reg_read(LP_CLK_CONF)>>2)&3u)!=2u)return false;
    memcpy((void*)0x50000080u,c5_v39_blob,sizeof(c5_v39_blob));
#if C5_V4_TX_COMPENSATION
    if(compensate)apply_tx_compensation((uint8_t*)0x50000080u);
#endif
    memset((void*)q,0,sizeof(*q));memset(&hp_ring,0,sizeof(hp_ring));
    q->hp_ring_addr=(uintptr_t)&hp_ring;
    q->flow=flow;q->ingress_addr=(uintptr_t)ingress;q->cells=V39_CELLS;
    q->uart_fifo=fifo;q->uart_status=status;q->uart_raw=raw;q->uart_clr=clr;barrier();prepared=true;
    if(!set_mem_mode(false))return false;
    reg_write(LP_AON_CORE0,reg_read(LP_AON_CORE0)&~(1u<<30));
    reg_write(LP_AON_LPCORE,reg_read(LP_AON_LPCORE)&~(1u<<31));
    reg_write(LP_PMU_PWR0,(reg_read(LP_PMU_PWR0)&~LP_FORCE_STALL)|LP_STALL_EN|LP_RESET_EN);
    reg_write(LP_PMU_WAKE,(reg_read(LP_PMU_WAKE)&~(LP_WAKE_MASK|LP_SLEEP_REQ))|1u);barrier();triggered=true;
    reg_write(LP_PMU_TRIGGER,reg_read(LP_PMU_TRIGGER)|(1u<<31));
    uint32_t begin=cycles();while(q->state!=V39_READY){if(q->state==V39_DONE||cycles()-begin>=HP_TIMEOUT)return false;}
    barrier();q->go=1;barrier();begin=cycles();
    while(q->state!=V39_LIVE){if(q->state==V39_DONE||cycles()-begin>=HP_TIMEOUT)return false;}
    return true;
}
bool c5_v39_stop(void){
    if(!prepared)return !poisoned;
    bool ack=true;q->stop=1;barrier();
    if(triggered){
        uint32_t begin=cycles();while(q->state!=V39_DONE&&cycles()-begin<HP_TIMEOUT){}
        ack=q->state==V39_DONE;barrier();
        reg_write(LP_PMU_WAKE,(reg_read(LP_PMU_WAKE)&~LP_WAKE_MASK)|LP_SLEEP_REQ);barrier();
        begin=cycles();while(!(reg_read(LP_PMU_PWR0)&(LP_WAITI_RDY|LP_STALL_RDY))&&cycles()-begin<HP_TIMEOUT){}
        if(!ack||!(reg_read(LP_PMU_PWR0)&(LP_WAITI_RDY|LP_STALL_RDY))){
            reg_write(LP_PMU_PWR0,reg_read(LP_PMU_PWR0)|LP_FORCE_STALL);barrier();begin=cycles();
            while(!(reg_read(LP_PMU_PWR0)&LP_STALL_RDY)&&cycles()-begin<HP_TIMEOUT){}
            poisoned=true;ack=false;
        }
    }
    if(!poisoned&&!set_mem_mode((mem_before&LP_MEM_STATUS)!=0)){poisoned=true;ack=false;}
    prepared=triggered=false;return ack;
}
