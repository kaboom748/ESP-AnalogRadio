// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Arduino.h>
#include "driver/uart.h"
#include "esp_cpu.h"
#include "arduino_runtime.h"
#include "e32_radio.h"
#if !CONFIG_IDF_TARGET_ESP32S3 || CONFIG_PM_ENABLE
#error "Select ESP32S3 Dev Module with a fixed CPU frequency."
#endif
#ifndef ISB_BENCH_UART
#define ISB_BENCH_UART 0
#endif
namespace hw {
constexpr unsigned baud=ISB_BENCH_UART?115200u:1500000u;
constexpr uint32_t minHz=2401000000u,maxHz=2482500000u;
constexpr uint32_t cpuHz=F_CPU, cyclesPerMs=cpuHz/1000u, iqRate=144000u;
constexpr uint32_t slotTicks=cpuHz/iqRate;
constexpr uint32_t slotRemainder=(cpuHz%iqRate)/16000u;
constexpr uint32_t slotDivisor=iqRate/16000u;
static_assert(slotTicks*iqRate+slotRemainder*16000u==cpuHz);
static_assert(iqRate==4u*36000u && cpuHz%40000u==0);
static inline __attribute__((always_inline)) uint32_t tick(){return esp_cpu_get_cycle_count();}
static_assert(cpuHz==240000000u,"Select 240 MHz for the ESP32-S3.");
constexpr char name[]="ESP32S3";
constexpr int txPin=43,rxPin=44;
constexpr auto uartClock=UART_SCLK_APB;
static inline esp_err_t init(){return e32_radio_init();}
static inline void idle(){e32_radio_idle();}
static inline uint32_t enter(){return e32_stream_enter();}
static inline void leave(uint32_t state){e32_stream_leave(state);}
// The S3 PHY rounds its PLL setting to integer kHz. Both frequencies
// here are in Hz. sendAudio checks that the requested RF exceeds the LO.
static inline uint32_t phaseStep(uint64_t hz,uint64_t lo){
  return uint32_t((((hz-lo)<<32)+iqRate/2)/iqRate);
}
} // namespace hw
