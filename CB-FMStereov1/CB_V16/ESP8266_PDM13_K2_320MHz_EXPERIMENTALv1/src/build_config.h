#pragma once

#define LIVE_USE_SDK_RF 1
#define LIVE_ASM_PCM 1

// ESP8266's linker keeps these functions and their literals in IRAM.
#define LIVE_IRAM_SECTION(name) __attribute__((section(".iram.text." name)))
