/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "c5_rx.h"

#ifndef C5_V4_RX_COMPENSATION
#define C5_V4_RX_COMPENSATION 0
#endif
#if C5_V4_RX_COMPENSATION != 0 && C5_V4_RX_COMPENSATION != 1
#error "C5_V4_RX_COMPENSATION must be 0 or 1"
#endif

typedef int32_t (*c5_rx_pcm_angle_cb_t)(int32_t i, int32_t q, int32_t previous_i,
                                         int32_t previous_q);

void c5_rx_pcm_prepare(unsigned profile, c5_rx_pcm_angle_cb_t angle);
#if C5_V4_RX_COMPENSATION
/* Bind the calibrated profile/carrier once after resetting the PCM decoder. */
void c5_rx_pcm_select_compensation(unsigned profile, uint64_t carrier_hz);
#endif
void c5_rx_pcm_set_sink(c5_rx_pcm_emit_cb_t emit, void *user);
/* One signed Q14 MPX sample at precisely 120 kHz, referred to 75 kHz peak
 * FM deviation. Missing IQ groups still advance the decoder's clock. */
void c5_rx_pcm_sample(int32_t mpx, bool valid, uint16_t strength);
