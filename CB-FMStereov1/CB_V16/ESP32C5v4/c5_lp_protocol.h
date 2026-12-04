/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#define C5_LP_QUEUE_ORDER 8u
#define C5_LP_QUEUE_LEN (1u << C5_LP_QUEUE_ORDER)
#define C5_LP_QUEUE_MASK (C5_LP_QUEUE_LEN - 1u)
#define C5_LP_FRAME_CYCLES 400u
#define C5_LP_TAIL_BATCH 16u /* power of two; ASM publishes tail in batches */
#define C5_LP_CRITICAL_LATE_CYCLES 48u
#define C5_LP_NCO_CODES 16u
#define C5_LP_PDM_CELLS 8u
#define C5_LP_CELL_CYCLES (C5_LP_FRAME_CYCLES/C5_LP_PDM_CELLS)
#define C5_LP_RF_FRACTION 0x600a0428u
#define C5_LP_RF_TONE1    0x600a041cu
#define C5_LP_RF_TONE2    0x600a0420u
/* HP produces eight fixed-width cells. LP executes only explicit commands.
 * neighbor_mask bit i selects the upper adjacent code during cell i. */
typedef struct { uint32_t base, neighbor, neighbor_mask; } c5_lp_frame_t;
typedef struct { uint32_t fraction, tone1, tone2; } c5_lp_code_t;
/* 32 bytes unchanged. commands: two bits per cell, 0=hold, 1=base,
 * 2=neighbor. Bit31 means RF words are identical to the same bank i-2.
 * HP resolves transitions including across frame boundaries. */
#define C5_LP_REUSE_BANK (1u << 31)
typedef struct {
    c5_lp_code_t base, neighbor;
    uint32_t commands, reserved;
} c5_lp_exec_frame_t;
/* Offsets in LP_source_reference/lp_switch.S are checked in c5_lp_tx.c. */
typedef struct {
    volatile uint32_t head, tail, stop, stopped;       /* 0..12 */
    volatile uint32_t underruns, late_edges, worst_late, live; /* 16..28 */
    volatile uint32_t ready, go, running, first_cycle; /* 32..44 */
    volatile uint32_t worst_edge, late_pdm, late_pwm; /* 48..56 */
    volatile uint32_t fault; /* 60: 1=late, 2=empty, 3=trap */
    volatile uint32_t eos, trap_cause, trap_pc, worst_width_error; /* 64..76 */
    c5_lp_exec_frame_t frames[C5_LP_QUEUE_LEN]; /* 80..8271 */
    volatile uint32_t irq_mie, irq_mstatus; /* 8272, 8276; startup readback */
    volatile uint32_t edge_count; /* 8280: completed NCO writes (triples) */
} c5_lp_shared_t;
