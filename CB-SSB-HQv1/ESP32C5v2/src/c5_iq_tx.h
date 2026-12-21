/* SPDX-License-Identifier: GPL-3.0-or-later
 * ESP32-C5 ISB TX, one CPU-paced write per complex sample. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Call prepare and key in ordinary task context, after stopping RX.
 * The LO is rounded to 1 kHz. Mix up by (carrier_hz - lo_hz) digitally.
 * The caller paces samples, bounds airtime and calls off + release on exit.
 * Only write is intended for the timed loop. */
bool c5_iq_tx_prepare(uint64_t carrier_hz,unsigned apwr);
typedef struct {
    unsigned mhz, native_rf, rf, bb, dc_index, rf_word, bb_word;
    int wifi_trim;
    bool calibrated, checked;
} C5TxStage;
const C5TxStage *c5_iq_tx_last_stage(void);
bool c5_iq_tx_profile(void);
bool c5_iq_tx_set_profile(bool enabled);
bool c5_iq_tx_preview(uint64_t carrier_hz, C5TxStage *out);
bool c5_iq_tx_key(void);
void c5_iq_tx_write(int i,int q);
void c5_iq_tx_off(void);
void c5_iq_tx_release(void);
uint64_t c5_iq_tx_lo_hz(void);
unsigned c5_iq_tx_rf(void);
const char *c5_iq_tx_error(void);
#ifdef __cplusplus
}
#endif
