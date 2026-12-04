/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "c6_tx.h"
#ifndef C6_V4_TX_COMPENSATION
#define C6_V4_TX_COMPENSATION 0
#endif
#if C6_V4_TX_COMPENSATION != 0 && C6_V4_TX_COMPENSATION != 1
#error "C6_V4_TX_COMPENSATION must be 0 or 1"
#endif
#define C6_PDM_CELLS 10u
#define C6_PDM_CAP 1024u
#define C6_PDM_MASK (C6_PDM_CAP-1u)
#define C6_PDM_LEAD 896u
#define C6_PDM_PREFILL 768u
// Separate input jitter buffer in HP SRAM. Legacy wire constants stay unchanged.
#define C6_PCM_CAP 128u
#define C6_PCM_MASK (C6_PCM_CAP-1u)
#define C6_PCM_STRIDE 360u
#define C6_PCM_CREDIT_WINDOW 96u
#define C6_PCM_CREDIT_STEP 4u
#define C6_PCM_START_PACKETS 64u
#define C6_PCM_PREFILL_WAIT_US 500000u
static inline uint32_t c6_pcm_credit_limit(uint32_t rendered_packets,uint32_t played_packets){
    const uint32_t free_limit=rendered_packets+C6_PCM_CAP;
    const uint32_t window_limit=played_packets+C6_PCM_CREDIT_WINDOW;
    return (int32_t)(free_limit-window_limit)>0?window_limit:free_limit;
}
#define C6_LP_CTRL 0x50003000u
#define C6_LP_READY 0xc60019a1u
#define C6_LP_LIVE 0xc60019a2u
#define C6_LP_DONE 0xc60019a3u
// LP prepares an auxiliary value for EVERY MPX sample. stereo is a packed
// signed16 L/R pair only on the original FIR input phase boundaries.
// aux = low signed16 pilot+RDS; high signed16 Difference[mpxPhase].
typedef struct {uint32_t stereo,aux;} c6_pdm_input_t;
typedef struct {
    uint32_t head,tail,eos,done;
    c6_pdm_input_t frames[C6_PDM_CAP];
} c6_pdm_ring_t;
typedef struct {
    uint32_t stop,state,go,flow,uart_fifo,uart_status,uart_raw,uart_clr,ring;
    uint32_t fault,trap,trap_pc,packets,bytes,rendered,credit,min_ingress,empty_ingress;
    uint32_t max_batch_per_sample,render_total,rx_peak,irq_mie,irq_mstatus;
    uint32_t ingress,packet_gap,packet_age,ingress_peak;
} c6_lp_ctrl_t;
#ifdef __cplusplus
extern "C" {
#endif
bool c6_lp_prepare(bool flow,uint32_t fifo,uint32_t status,uint32_t raw,uint32_t clr
#if C6_V4_TX_COMPENSATION
                   ,uint32_t frequency
#endif
);
bool c6_lp_stop(void);
bool c6_lp_quiescent(void);
volatile c6_lp_ctrl_t *c6_lp_control(void);
volatile c6_pdm_ring_t *c6_pdm_ring(void);
const char *c6_pdm10_run(c6_tx_stats_t *stats);
#ifdef __cplusplus
}
#endif
