#include "src/raw_capture.h"

// The hardware capture engine writes 0x3ffe8000 directly. Keep this the
// first initialized object in the sketch; RAW startup verifies its address.
RawCaptureStorage rawCaptureStorage __attribute__((section(".data"), used, aligned(4))) =
    {{0x49514350u}, {0x47554152u}};

void setupModulator();
void pollModulator();

void setup() { setupModulator(); }
void loop() { pollModulator(); }
