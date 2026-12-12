#pragma once

#define LIVE_USE_SDK_RF 1
#define LIVE_ASM_PCM 1

// The original V16 HTML negotiates PCMR through CAPS.
#ifndef LIVE_RX_MPX3
#define LIVE_RX_MPX3 0
#endif
#ifndef LIVE_RX_WIDE_CAPTURE
#define LIVE_RX_WIDE_CAPTURE 0
#endif
#ifndef LIVE_RX_IQ_MODE1
#define LIVE_RX_IQ_MODE1 (!LIVE_RX_MPX3)
#endif
#ifndef LIVE_RX_IQ_WINDOW
#define LIVE_RX_IQ_WINDOW (LIVE_RX_WIDE_CAPTURE ? 64 : LIVE_RX_IQ_MODE1 ? 108 : 32)
#endif
#ifndef LIVE_RX_RF_GAIN
#define LIVE_RX_RF_GAIN ((LIVE_RX_MPX3 || LIVE_RX_WIDE_CAPTURE) ? 1 : 0)
#endif
#ifndef LIVE_RX_PREDEC_RDS
#define LIVE_RX_PREDEC_RDS (!LIVE_RX_MPX3 && !LIVE_RX_WIDE_CAPTURE)
#endif

// ESP8266's linker keeps these functions and their literals in IRAM.
#define LIVE_IRAM_SECTION(name) __attribute__((section(".iram.text." name)))
