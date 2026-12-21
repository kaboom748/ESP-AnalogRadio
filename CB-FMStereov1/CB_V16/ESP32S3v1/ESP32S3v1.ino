/* SPDX-License-Identifier: GPL-3.0-or-later
 * CB FM Stereo V16 / ESP32-S3, UART0 via GPIO43 and GPIO44.
 * Port of kaboom748/ESP-AnalogRadio ESP32v4, commit 00c9bdca36.
 */
#include <Arduino.h>
#include <esp_arduino_version.h>
#include "src/arduino_runtime.h"
#if !CONFIG_IDF_TARGET_ESP32S3 || ESP_ARDUINO_VERSION != ESP_ARDUINO_VERSION_VAL(3,3,12)
#error "Select ESP32S3 Dev Module with Arduino-ESP32 3.3.12"
#endif
extern "C" void cb_fm_stereo_run();
void setup() {
    if(e32_arduino_runtime_prepare()!=ESP_OK)for(;;) delay(1000);
    cb_fm_stereo_run();
}
void loop() {delay(1000);}
