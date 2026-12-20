// SPDX-License-Identifier: GPL-3.0-or-later
#include <Arduino.h>
#include <esp_arduino_version.h>
#include "src/arduino_runtime.h"
#if !CONFIG_IDF_TARGET_ESP32C5 || ESP_ARDUINO_VERSION != ESP_ARDUINO_VERSION_VAL(3,3,12)
#error "Use ESP32-C5 Arduino 3.3.12"
#endif
extern void isbService();
void setup() {
  if(c5_arduino_runtime_prepare()==ESP_OK) isbService();
}
void loop() { delay(1000); }
