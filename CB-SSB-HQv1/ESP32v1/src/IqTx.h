/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
/* Task context. No receive stream may own the PHY. prepare() leaves TX
 * disabled. Read the actual LO and usable excursion before keying. */
bool iq_tx_prepare(uint64_t carrier_hz, unsigned apwr);
uint64_t iq_tx_lo_hz(void);
unsigned iq_tx_limit(void);
bool iq_tx_key(void);

/* The caller parks the peer and masks local interrupts during the stream.
 * Write zero before unmasking. Check ok() at least once per PCM pair. */
void iq_tx_write(int i, int q);
bool iq_tx_ok(void);

/* Back in task context. Always release after use or a failed key. */
void iq_tx_off(void);
void iq_tx_release(void);
const char *iq_tx_error(void);

/* Calibration banks, not antenna or gain selectors. Idle only. */
bool iq_tx_set_bank(unsigned bank);
unsigned iq_tx_bank(void);
#ifdef __cplusplus
}
#endif
