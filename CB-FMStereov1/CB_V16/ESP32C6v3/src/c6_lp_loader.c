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
bool c6_lp_prepare(bool flow,uint32_t fifo,uint32_t status,uint32_t raw,uint32_t clr){
    if(prepared||triggered||poisoned)return false;
    oldmem=rr(LP_AON_LPBUS_REG);oldclock=rr(LP_CLKRST_LP_CLK_CONF_REG);prepared=true;
    // C6: bit2=1 selects 40 MHz XTAL/2; C5's 2-bit selector is not applicable.
    wr(LP_CLKRST_LP_CLK_CONF_REG,oldclock|LP_CLKRST_FAST_CLK_SEL);barrier();
    if(!(rr(LP_CLKRST_LP_CLK_CONF_REG)&LP_CLKRST_FAST_CLK_SEL))return false;
    if(!mem_mode(true))return false;
    memcpy((void*)0x50000080u,c6_lp_blob,sizeof(c6_lp_blob));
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
