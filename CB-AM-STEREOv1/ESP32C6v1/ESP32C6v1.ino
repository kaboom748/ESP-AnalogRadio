/* SPDX-License-Identifier: GPL-3.0-or-later
 * CB AM Stereo C-QUAM Universal V1. Arduino-ESP32 3.3.12. UART0 at 1500000 8N1.
 * RX via hardware I/Q accumulation. Direct I/Q TX on explicit PTT only.
 */
#include <Arduino.h>
#include <esp_arduino_version.h>
#include "src/arduino_runtime.h"
#if !CONFIG_IDF_TARGET_ESP32C6
#error "Select ESP32C6 Dev Module"
#endif
#if ESP_ARDUINO_VERSION != ESP_ARDUINO_VERSION_VAL(3,3,12)
#error "Use Espressif Arduino-ESP32 3.3.12"
#endif
extern void isbService();
void setup() {
    if(c6_arduino_runtime_prepare()!=ESP_OK)for(;;)delay(1000);
    isbService();
}
void loop() {delay(1000);}
