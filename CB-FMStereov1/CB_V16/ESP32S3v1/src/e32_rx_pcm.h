/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "e32_rx.h"

#ifndef E32_V4_RX_COMPENSATION
#define E32_V4_RX_COMPENSATION 0
#endif
#if E32_V4_RX_COMPENSATION != 0 && E32_V4_RX_COMPENSATION != 1
#error "E32_V4_RX_COMPENSATION must be 0 or 1"
#endif

#ifdef __cplusplus
extern "C" {
#endif

bool s3_rx_simd_selftest(void);

typedef int32_t (*e32_rx_pcm_angle_cb_t)(int32_t i, int32_t q, int32_t previous_i,
                                         int32_t previous_q);

void e32_rx_pcm_prepare(unsigned profile, e32_rx_pcm_angle_cb_t angle);
#if E32_V4_RX_COMPENSATION
void e32_rx_pcm_select_compensation(unsigned profile, uint32_t carrier_hz);
#endif
void e32_rx_pcm_set_sink(uint8_t *frame, e32_rx_pcm_commit_cb_t commit, void *user);
/* One signed Q14 MPX sample at 120 kHz, referred to 75 kHz peak
 * FM deviation. Missing IQ groups still advance the decoder's clock. */
void e32_rx_pcm_sample(int32_t mpx, bool valid, uint16_t strength);

#ifdef __cplusplus
}
#endif
