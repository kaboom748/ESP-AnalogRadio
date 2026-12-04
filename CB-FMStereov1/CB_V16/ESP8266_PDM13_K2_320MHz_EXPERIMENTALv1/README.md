***Lower RF TX Power on ESP32 (ESP32 TX will be OK on RX from ESP8266)
***Adjust APWR on both side.... 

<img width="2048" height="1770" alt="download" src="https://github.com/user-attachments/assets/1f638858-bfe4-4e96-9218-ca28a5174cf8" />

TX audio comparison
Same ESP8266, fixed antenna, and the same PCM12 test signal. Received RF levels matched within 0.18 dB, and measured 1 kHz peak FM deviation matched within 11 Hz.
HackRF measurement	Stock V2	PDM13 K2, two takes
8 kHz stereo SINAD	22.6–22.7 dB	24.1–25.7 dB
14 kHz stereo SINAD	20.5–20.9 dB	22.1–24.1 dB
14 kHz mono-only SINAD	41.2 dB	32.6–33.3 dB
1 kHz stereo separation	39.2–39.7 dB	30.7–32.4 dB
Local-oscillator spur, 312.5 kHz below the carrier	≈ −39 dBc	≈ −20 dBc

# ESP8266 PDM13 K2 at 320 MHz

Open `ESP8266_PDM13_K2_320MHz.ino` in Arduino IDE. Keep the `src` folder next
to the sketch. Select the following settings, then click **Verify**.

| Arduino IDE setting | Value |
|---|---|
| ESP8266 board package | 3.1.2 |
| Board | LOLIN(WEMOS) D1 R2 & mini |
| CPU Frequency | 160 MHz |
| Flash Size | 4MB (FS:1MB OTA:~1019KB) |
| MMU | 16KB cache + 48KB IRAM (IRAM) |

The firmware applies the 320 MHz dynamic clock profile at run time. The
firmware defaults to PDM13 and retains the original PDM10 fallback when
more than one cell deadline is missed in a block. IRAM placement is
specified in the sources.

Arduino IDE builds with its standard linker layout, so its binary can
differ byte for byte from the earlier bench image.
