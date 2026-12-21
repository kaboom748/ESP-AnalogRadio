// Wemos ISB V2, based on R13. Same Tools menu profile as WemosV16SoloOpt.
// ESP8266 Arduino 3.1.2, LOLIN(WEMOS) D1 R2 & mini, 160 MHz.
// MMU: 16KB cache + 48KB IRAM (IRAM). Flash: 4MB, FS 2MB or 1MB.
// Select 115200 for uploading. The V14 audio protocol uses 1500000.
#include <Arduino.h>
#include "IsbPlatform.h"
#include "Tx.h"

void setup() { isb::init(); }
void loop()  { isb::poll(); }
