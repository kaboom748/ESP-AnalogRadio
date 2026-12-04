/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_attr.h"
// LP SRAM: 0x50000080..0x500017ff code/data/bss, control at 0x1800,
// stack below 0x2000. V43: 8 KiB plan ring and its mailbox in HP DRAM.
// V46: 1 = original V18 centered hybrid/PWM, 0 = pure PDM (full RF writes).
// Only HP scheduling changes. LP binary and its descriptor stay identical.
// V47: bench-only, bounded four-plateau RF isolation test.
// 1: fixed NCO sequence; 0: normal continuous PCM12 PDM16.
#ifndef C5_V47_RF_TEST
#define C5_V47_RF_TEST 0
#endif
#ifndef C5_TX_V18_REFERENCE
#define C5_TX_V18_REFERENCE 0
#endif
#ifndef C5_V4_TX_COMPENSATION
#define C5_V4_TX_COMPENSATION 0
#endif
#if C5_V47_RF_TEST && C5_TX_V18_REFERENCE
#error "V47 RF isolation uses pure PDM timing"
#endif
// V48: logical LP center K8 is unchanged. Shift the physical NCO center
// only for continuous PCM12 pure PDM. 16=K8,18=K9,19=K9.5,20=K10.
// 19 maximizes the deviation range entirely within coarse group K8..K11.
#ifndef C5_V48_CENTER_X2
#define C5_V48_CENTER_X2 19u
#endif
#if C5_V48_CENTER_X2 != 16u && C5_V48_CENTER_X2 != 18u && C5_V48_CENTER_X2 != 19u && C5_V48_CENTER_X2 != 20u
#error "V48 center must be 16,18,19 or 20 (twice physical NCO code)"
#endif
#define V47_STAGE_FRAMES 240000u // two seconds at 120 kHz
#define V47_STAGE_COUNT 4u
#define V39_CTRL 0x50001800u
#define V39_CAP 2048u
#define V39_MASK (V39_CAP-1u)
#ifndef V39_CELLS
// Use the validated 8-cell timing for the isolation test, so the test
// compares RF groups rather than the maximum edge rate of the CPU.
// Continuous audio (C5_V47_RF_TEST=0) is PDM16.
#if C5_V47_RF_TEST
#define V39_CELLS 8u
#else
#define V39_CELLS 16u
#endif
#endif
#if C5_V4_TX_COMPENSATION && (V39_CELLS != 16u || C5_V47_RF_TEST || C5_TX_V18_REFERENCE)
#error "C5 V4 TX compensation is calibrated for the continuous PCM12 PDM16 path"
#endif
#define V39_READY 0xc50039a1u
#define V39_LIVE 0xc50039a2u
#define V39_DONE 0xc50039a3u
#define V39_UART_ERROR_MASK 28u
// One writer for each field. No lock or read-modify-write across cores.
typedef struct {
    uint32_t stop, state, go, flow, uart_fifo, uart_status, uart_raw, uart_clr, ingress_addr, cells;
    uint32_t head, tail, fault, eos, bytes, packets, rendered, max_render_cycles, max_loop_cycles;
    uint32_t min_lead, irq_mie, irq_mstatus, rx_peak, credit, ingress_peak, trap, trap_pc, render_total;
    uint32_t min_ingress, empty_ingress, max_batch_cycles, batches;
    uint32_t hp_ring_addr; // offset 128, also used by LP trap handler
} v39_shared_t;
// Each index has one writer. LP publishes head/eos/done; HP publishes tail.
// Both cores use the same physical HP DRAM address, no cache or PSRAM.
typedef struct {
    uint32_t head, tail, eos, done;
    uint32_t plans[V39_CAP];
} v43_ring_t;
#ifdef __cplusplus
extern "C" {
#endif
void *c5_tx_v39_ingress(void);
bool c5_v39_prepare(bool flow, void *ingress, uint32_t fifo, uint32_t status, uint32_t raw, uint32_t clr
#if C5_V4_TX_COMPENSATION
                    , uint64_t frequency
#endif
);
bool c5_v39_stop(void);
volatile v39_shared_t *c5_v39_control(void);
volatile v43_ring_t *c5_v43_ring(void);
#ifdef __cplusplus
}
#endif
