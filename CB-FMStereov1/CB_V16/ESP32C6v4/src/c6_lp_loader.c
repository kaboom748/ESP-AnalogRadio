/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "c6_pdm10.h"
#include "c6_lp_blob.h"
#include "esp_cpu.h"
#include "esp_attr.h"
#include "soc/lp_aon_reg.h"
#include "soc/lp_clkrst_reg.h"
#include "soc/pmu_reg.h"
#include <string.h>
#include <stddef.h>
_Static_assert(sizeof(c6_lp_ctrl_t)==108 && offsetof(c6_lp_ctrl_t,ring)==32 && offsetof(c6_lp_ctrl_t,fault)==36 && offsetof(c6_lp_ctrl_t,trap)==40,"LP ABI");
_Static_assert(sizeof(c6_pdm_ring_t)==8192+16 && offsetof(c6_pdm_ring_t,frames)==16,"ring ABI");
_Static_assert(sizeof(c6_lp_blob)<=C6_LP_CTRL-0x50000080u,"LP code overlap");
#define TIMEOUT 3200000u
static volatile c6_lp_ctrl_t *const q=(volatile c6_lp_ctrl_t*)C6_LP_CTRL;
static DRAM_ATTR __attribute__((aligned(16))) c6_pdm_ring_t hot;
static DRAM_ATTR __attribute__((aligned(16))) uint32_t ingress[C6_PCM_CAP][C6_PCM_STRIDE/4u];
_Static_assert(sizeof(ingress)==46080u,"PCM jitter ring");
static bool prepared,triggered,poisoned,quiet=true;
static uint32_t oldmem,oldclock;
#if C6_V4_TX_COMPENSATION
#if !defined(C6_V4_TX_COMP_FREQUENCY_HZ) || !defined(C6_V4_TX_COMP_I_Q14) || !defined(C6_V4_TX_COMP_Q_Q14)
#error "Set the measured C6 V4 TX frequency and both Q14 carrier coefficients"
#endif
_Static_assert(C6_V4_TX_COMP_FREQUENCY_HZ >= UINT32_C(2401000000) &&
               C6_V4_TX_COMP_FREQUENCY_HZ <= UINT32_C(2482500000),"Unsupported TX calibration frequency");
_Static_assert(C6_V4_TX_COMP_I_Q14 >= 12288 && C6_V4_TX_COMP_I_Q14 <= 18432 &&
               C6_V4_TX_COMP_Q_Q14 >= -4096 && C6_V4_TX_COMP_Q_Q14 <= 4096,
               "TX carrier correction requires in-phase gain 0.75..1.125 and quadrature within +/-0.25");
_Static_assert(INT64_C(1) * C6_V4_TX_COMP_I_Q14 * C6_V4_TX_COMP_I_Q14 +
               INT64_C(1) * C6_V4_TX_COMP_Q_Q14 * C6_V4_TX_COMP_Q_Q14 <= INT64_C(18432) * 18432,
               "TX stereo-carrier gain exceeds 1.125");
enum { DifferenceOffset = 0xc80, DifferenceLength = 120, CarrierScale = 16384 };
_Static_assert(sizeof(c6_lp_blob) == 3440 &&
               DifferenceOffset + DifferenceLength * 2 == sizeof(c6_lp_blob),"Unknown TX LP image layout");

static bool known_tx_lp_image(void){
    // FNV-1a of the stock C6 v3 LP image, which supplies the carrier to the HP mixer.
    uint32_t hash=UINT32_C(2166136261);
    for(size_t i=0;i<sizeof(c6_lp_blob);++i)
        hash=(hash^c6_lp_blob[i])*UINT32_C(16777619);
    return hash==UINT32_C(0xb1a7b200);
}

static int32_t stock_difference(unsigned phase){
    const uint8_t *entry=c6_lp_blob+DifferenceOffset+phase*2;
    return entry[0]+256*((int32_t)(entry[1]^0x80u)-128);
}

static void apply_tx_compensation(uint8_t *image){
    // The LP sends these L-R coefficients to the HP stereo mixer. Substitute
    // the table before LP starts to retain its original timing and ring layout.
    // At 38 kHz / 120 kHz, an advance of 45 samples gives +90 degrees.
    for(unsigned phase=0;phase<DifferenceLength;++phase){
        const int32_t in_phase=stock_difference(phase);
        const int32_t quadrature=stock_difference((phase+45)%DifferenceLength);
        const int32_t scaled=C6_V4_TX_COMP_I_Q14*in_phase+C6_V4_TX_COMP_Q_Q14*quadrature;
        const int32_t half=CarrierScale/2;
        const uint16_t value=(uint16_t)((scaled+(scaled<0?-half:half))/CarrierScale);
        uint8_t *entry=image+DifferenceOffset+phase*2;
        entry[0]=(uint8_t)value;
        entry[1]=(uint8_t)(value>>8);
    }
}
#endif
static inline void barrier(void){__asm__ volatile("fence iorw,iorw":::"memory");}
static inline uint32_t rr(uint32_t a){return *(volatile uint32_t*)a;}
static inline void wr(uint32_t a,uint32_t v){*(volatile uint32_t*)a=v;}
static inline uint32_t tick(void){return esp_cpu_get_cycle_count();}
static bool mem_mode(bool hp){
    uint32_t v=rr(LP_AON_LPBUS_REG);
    wr(LP_AON_LPBUS_REG,(v&~(LP_AON_FAST_MEM_MUX_SEL|LP_AON_FAST_MEM_MUX_SEL_UPDATE))|
       (hp?LP_AON_FAST_MEM_MUX_SEL:0u)|LP_AON_FAST_MEM_MUX_SEL_UPDATE);barrier();
    const uint32_t start=tick();
    do {v=rr(LP_AON_LPBUS_REG);if((v&LP_AON_FAST_MEM_MUX_FSM_IDLE)&&!!(v&LP_AON_FAST_MEM_MUX_SEL_STATUS)==hp)return true;}
    while(tick()-start<TIMEOUT);return false;
}
volatile c6_lp_ctrl_t *c6_lp_control(void){return q;}
volatile c6_pdm_ring_t *c6_pdm_ring(void){return &hot;}
bool c6_lp_quiescent(void){return quiet;}
bool c6_lp_prepare(bool flow,uint32_t fifo,uint32_t status,uint32_t raw,uint32_t clr
#if C6_V4_TX_COMPENSATION
                   ,uint32_t frequency
#endif
){
    if(prepared||triggered||poisoned)return false;
#if C6_V4_TX_COMPENSATION
    const bool compensate=frequency==C6_V4_TX_COMP_FREQUENCY_HZ;
    if(compensate&&!known_tx_lp_image())return false;
#endif
    oldmem=rr(LP_AON_LPBUS_REG);oldclock=rr(LP_CLKRST_LP_CLK_CONF_REG);prepared=true;
    // C6: bit2=1 selects 40 MHz XTAL/2; C5's 2-bit selector is not applicable.
    wr(LP_CLKRST_LP_CLK_CONF_REG,oldclock|LP_CLKRST_FAST_CLK_SEL);barrier();
    if(!(rr(LP_CLKRST_LP_CLK_CONF_REG)&LP_CLKRST_FAST_CLK_SEL))return false;
    if(!mem_mode(true))return false;
    memcpy((void*)0x50000080u,c6_lp_blob,sizeof(c6_lp_blob));
#if C6_V4_TX_COMPENSATION
    if(compensate)apply_tx_compensation((uint8_t*)0x50000080u);
#endif
    memset((void*)q,0,sizeof(*q));memset(&hot,0,sizeof(hot));
    q->flow=flow;q->uart_fifo=fifo;q->uart_status=status;q->uart_raw=raw;q->uart_clr=clr;
    q->ring=(uintptr_t)&hot;q->ingress=(uintptr_t)ingress;barrier();
    if(!mem_mode(false))return false;
    wr(LP_AON_LPCORE_REG,rr(LP_AON_LPCORE_REG)&~LP_AON_LPCORE_DISABLE);
    wr(PMU_LP_CPU_PWR0_REG,(rr(PMU_LP_CPU_PWR0_REG)&~PMU_LP_CPU_FORCE_STALL)|PMU_LP_CPU_SLP_STALL_EN|PMU_LP_CPU_SLP_RESET_EN);
    wr(PMU_LP_CPU_PWR1_REG,(rr(PMU_LP_CPU_PWR1_REG)&~(PMU_LP_CPU_WAKEUP_EN_M|PMU_LP_CPU_SLEEP_REQ))|1u);
    barrier();triggered=true;quiet=false;
    wr(PMU_HP_LP_CPU_COMM_REG,PMU_HP_TRIGGER_LP);barrier();
    uint32_t begin=tick();while(q->state!=C6_LP_READY){if(q->state==C6_LP_DONE||tick()-begin>=TIMEOUT)return false;}
    barrier();q->go=1;barrier();begin=tick();
    while(q->state!=C6_LP_LIVE){if(q->state==C6_LP_DONE||tick()-begin>=TIMEOUT)return false;}
    return true;
}
bool c6_lp_stop(void){
    if(!prepared)return !poisoned;
    bool ack=true;
    if(triggered){
        q->stop=1;barrier();uint32_t start=tick();while(q->state!=C6_LP_DONE&&tick()-start<TIMEOUT){}
        ack=q->state==C6_LP_DONE;barrier();
        wr(PMU_LP_CPU_PWR1_REG,(rr(PMU_LP_CPU_PWR1_REG)&~PMU_LP_CPU_WAKEUP_EN_M)|PMU_LP_CPU_SLEEP_REQ);barrier();
        start=tick();while(!(rr(PMU_LP_CPU_PWR0_REG)&(PMU_LP_CPU_WAITI_RDY|PMU_LP_CPU_STALL_RDY))&&tick()-start<TIMEOUT){}
        quiet=!!(rr(PMU_LP_CPU_PWR0_REG)&(PMU_LP_CPU_WAITI_RDY|PMU_LP_CPU_STALL_RDY));
        if(!ack||!quiet){
            wr(PMU_LP_CPU_PWR0_REG,rr(PMU_LP_CPU_PWR0_REG)|PMU_LP_CPU_FORCE_STALL);barrier();start=tick();
            while(!(rr(PMU_LP_CPU_PWR0_REG)&PMU_LP_CPU_STALL_RDY)&&tick()-start<TIMEOUT){}
            quiet=!!(rr(PMU_LP_CPU_PWR0_REG)&PMU_LP_CPU_STALL_RDY);poisoned=true;ack=false;
        }
    }
    if(quiet){if(!mem_mode(!!(oldmem&LP_AON_FAST_MEM_MUX_SEL_STATUS))){poisoned=true;ack=false;}
        wr(LP_CLKRST_LP_CLK_CONF_REG,oldclock);barrier();}
    prepared=triggered=false;return ack&&quiet;
}
