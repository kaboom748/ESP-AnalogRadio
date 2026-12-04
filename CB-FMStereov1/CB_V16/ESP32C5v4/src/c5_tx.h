/* SPDX-License-Identifier: GPL-3.0-or-later
 * CB_FM_STEREOv13 native C5 continuous NCO MPX transmitter.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define C5_TX_PCM_HZ 120000u
#define C5_TX_IQ_HZ 120000u /* One MPX interval; modulation is native NCO. */
#define C5_TX_RING_SAMPLES 16384u
#define C5_TX_START_LEVEL 4096u
#define C5_TX_MPX_Q4_FULL_SCALE (2047 * 16)
typedef struct {
    uint32_t samples,underruns,zero_samples,timer_skips,ring_drops;
    uint32_t min_queue,max_queue,max_late_cycles,late_slots;
    uint32_t startup_cycles,startup_dco_changes;
    uint32_t pcm_tail_underruns;
    uint32_t pdm_samples,pwm_samples,pdm_timing_fallbacks;
    uint32_t pdm_late_edges,pdm_max_late_cycles;
    uint32_t lp_frames,lp_underruns;
    uint32_t lp_published,lp_pending_stop,lp_min_pending,lp_reused_pairs;
    uint32_t lp_width_error_cycles,lp_irq_mie,lp_irq_mstatus;
    uint32_t lp_max_service_gap_cycles,lp_max_refill_cycles,lp_refills,lp_mpx_empty_services;
    uint32_t lp_low_ready,lp_low_empty,lp_max_slice_cycles,lp_max_publish_gap_cycles;
    uint32_t lp_slices;
    uint32_t lp_late_pdm,lp_late_pwm,lp_bank_reuse,lp_edges;
    uint64_t lp_run_cycles; // reconstructed after RF off; no 17.9 s wrap
    uint32_t lp_mpx_min_live,lp_low_streak_max;
    uint32_t hp_fault_cell; // 0..15 on missed edge; UINT32_MAX if none
    uint32_t hp_rf_test_stage; // 1..4 in V47 isolation test, 0 otherwise
    bool lp_test_done,lp_stats_valid;
} c5_tx_stats_t;
/* init prepares only tables: it emits no RF and starts no Wi-Fi. */
bool c5_tx_init(void);
bool c5_tx_start(uint64_t carrier_hz,uint8_t apwr);
bool c5_tx_start_pcm(uint64_t carrier_hz,uint8_t apwr);
/* Idle selection for PCM12. Legacy MPX always uses the original PWM. */
bool c5_tx_set_hybrid(bool enabled);
bool c5_tx_hybrid_enabled(void);
void c5_tx_run(void (*pump)(void *),void *user);
void c5_tx_stop(void);
void c5_tx_finish(void);
bool c5_tx_is_active(void);
size_t c5_tx_free_samples(void);
size_t c5_tx_queued_samples(void);
size_t c5_tx_feed(const uint8_t *samples,size_t count);
/* The on-device mixer retains four fractional bits beyond PCM12 units. */
bool c5_tx_enqueue_mpx_q4(int16_t sample);
uint32_t c5_tx_pcm_played(void);
/* Unbounded before TX and when LP owns the RF edges; legacy uses its deadline. */
uint32_t c5_tx_pcm_pump_budget(void);
/* True only during HP producer's bounded UART-only service between committed slices. */
bool c5_tx_pcm_refilling(void);
bool c5_tx_stage(uint16_t offset,uint8_t sample);
bool c5_tx_commit(size_t count);
void c5_tx_set_protected(bool protected_stream);
const char *c5_tx_fault(void);
void c5_tx_get_stats(c5_tx_stats_t *stats);
#ifdef __cplusplus
}
#endif
