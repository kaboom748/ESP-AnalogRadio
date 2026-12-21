// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Arduino.h>
#include "driver/uart.h"
#include "esp_cpu.h"
#include "arduino_runtime.h"
#if CONFIG_IDF_TARGET_ESP32
#include "xtensa/xtruntime.h"
#include "e32_radio.h"
#elif CONFIG_IDF_TARGET_ESP32C6
#include "c6_radio.h"
#else
#error "This port supports ESP32 or ESP32-C6 only."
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
#if CONFIG_IDF_TARGET_ESP32
static_assert(cpuHz==240000000u,"Select 240 MHz for the Classic.");
constexpr char name[]="ESP32";
constexpr int txPin=1,rxPin=3;
constexpr auto uartClock=UART_SCLK_APB;
static inline esp_err_t init(){return e32_radio_init();}
static inline void idle(){e32_radio_idle();}
static inline uint32_t enter(){return e32_stream_enter();}
static inline void leave(uint32_t state){e32_stream_leave(state);}
#else
static_assert(cpuHz==160000000u,"Select 160 MHz for ESP32-C6.");
constexpr char name[]="C6";
constexpr int txPin=16,rxPin=17;
constexpr auto uartClock=UART_SCLK_PLL_F80M;
static inline esp_err_t init(){return c6_radio_init();}
static inline void idle(){c6_radio_idle();}
static inline uint32_t enter(){
  uint32_t state;
  asm volatile("csrrci %0,mstatus,8":"=r"(state)::"memory");
  return state;
}
static inline void leave(uint32_t state){asm volatile("csrw mstatus,%0"::"r"(state):"memory");}
#endif
// Center at the requested RF frequency, compensating only PLL rounding.
// Use units of 1/16 Hz. The Classic PLL grid (1 MHz/1024) is exact here.
static inline uint32_t phaseStep(uint64_t hz,uint64_t lo){
#if CONFIG_IDF_TARGET_ESP32
  uint64_t lo16=((lo*1024u+500000u)/1000000u)*15625u;
#else
  uint64_t lo16=lo*16u;
#endif
  return uint32_t((((hz*16u-lo16)<<28)+iqRate/2)/iqRate);
}
} // namespace hw
