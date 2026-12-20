// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Arduino.h>
#include <cstring>

// Fail at build time for CPU, memory and SDK options that cannot run
// this transceiver. The D1 mini profile supplies its own SDK automatically.
#if !defined(ARDUINO_ARCH_ESP8266)
#error "Select LOLIN(WEMOS) D1 R2 & mini in the ESP8266 board package."
#endif
#if !defined(F_CPU) || F_CPU != 160000000L
#error "AM stereo requires Tools > CPU Frequency > 160 MHz."
#endif
#if !defined(MMU_IRAM_SIZE) || MMU_IRAM_SIZE != 0xC000 || !defined(MMU_ICACHE_SIZE) || MMU_ICACHE_SIZE != 0x4000 || defined(MMU_IRAM_HEAP)
#error "AM stereo requires Tools > MMU > 16KB cache + 48KB IRAM (IRAM), without a second heap."
#endif

namespace isb {
// Match the library actually linked, independently of the board name.
// The Arduino build flag NONOSDK22x_190703 maps to the 2.2.2-dev SDK version string.
inline bool matchesSdk(const char *version){
  if(!version)return false;
#if defined(NONOSDK22x_190703) && !defined(NONOSDK305)
  return !std::strcmp(version,"2.2.2-dev(38a443e)");
#elif defined(NONOSDK305) && !defined(NONOSDK22x_190703)
  return !std::strncmp(version,"3.0.5",5) && (version[5]=='(' || version[5]=='\0');
#else
#error "Unsupported SDK. Select LOLIN(WEMOS) D1 R2 & mini with ESP8266 3.1.2, or Generic ESP8266 with NONOS SDK 3.0.5."
#endif
}
} // namespace isb
