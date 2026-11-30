/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "c5_v39.h"
#include "c5_v39_blob.h"
#include "esp_cpu.h"
#include <string.h>
#include <stddef.h>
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
bool c5_v39_prepare(bool flow,void *ingress,uint32_t fifo,uint32_t status,uint32_t raw,uint32_t clr){
    if(poisoned||prepared||triggered||!ingress||((uintptr_t)ingress&3u))return false;
    mem_before=reg_read(LP_AON_LPBUS);
    reg_write(LP_CLK_CONF,(reg_read(LP_CLK_CONF)&~(3u<<2))|(2u<<2));barrier();
    if(((reg_read(LP_CLK_CONF)>>2)&3u)!=2u)return false;
    memcpy((void*)0x50000080u,c5_v39_blob,sizeof(c5_v39_blob));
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
