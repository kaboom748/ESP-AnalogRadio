#include <Arduino.h>
#include <ESP8266WiFi.h>

extern "C" {
#include <user_interface.h>
#include <ets_sys.h>
[[noreturn]] void runLiveRadio();
}

void setup() {
  WiFi.persistent(false);
  wifi_station_set_auto_connect(0);
  WiFi.mode(WIFI_OFF);
  Serial.begin(115200, SERIAL_8N1);
  Serial.setDebugOutput(false);
  Serial.println(F("LIVE SDK BOOT"));
  Serial.flush();
  system_set_os_print(0);
  ETS_UART_INTR_DISABLE();
  *reinterpret_cast<volatile uint32_t*>(0x6000000cu) = 0;
  runLiveRadio();
}

void loop() {}
