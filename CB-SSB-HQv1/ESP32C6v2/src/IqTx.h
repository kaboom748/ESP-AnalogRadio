/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* prepare/key/off/release run outside the timing loop, with RX stopped.
 * Use the actual rounded LO to translate the ISB waveform in software.
 * The caller owns sample pacing, stream duration, and release on exit. */
bool iq_tx_prepare(uint64_t carrier_hz, unsigned apwr);
bool iq_tx_key(void);
unsigned iq_tx_limit(void);
void iq_tx_write(int i, int q);
bool iq_tx_ok(void);
void iq_tx_off(void);
void iq_tx_release(void);
uint64_t iq_tx_lo_hz(void);
unsigned iq_tx_rf(void);
typedef struct {
    unsigned channel, native_rf, rf, bb, dc_index, rf_word, bb_word;
    int wifi_trim;
    bool calibrated, checked;
} C6TxStage;
const C6TxStage *iq_tx_last_stage(void);
bool iq_tx_preview(unsigned channel, C6TxStage *out);
bool iq_tx_set_profile(bool calibrated);
bool iq_tx_profile(void);
const char *iq_tx_error(void);

#ifdef __cplusplus
}
#endif
