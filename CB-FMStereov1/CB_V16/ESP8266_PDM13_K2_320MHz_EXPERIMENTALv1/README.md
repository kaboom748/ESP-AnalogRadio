<img width="1440" height="464" alt="download" src="https://github.com/user-attachments/assets/69f43749-2d5f-4126-a0ea-381cfcc8f7ce" />
Experimental 320 MHz overclock

Some ESP8266 boards may fail to reach or sustain 320 MHz. To reduce startup risk, the firmware boots at 160 MHz and initializes the radio before attempting the switch to 320 MHz. It checks the clock before continuing. If the check fails, it aborts the operation and attempts to return to 160 MHz.


***Lower RF TX Power on ESP32 (ESP32 TX will be OK on RX from ESP8266)
***Adjust APWR on both side.... 

<img width="2048" height="1770" alt="download" src="https://github.com/user-attachments/assets/1f638858-bfe4-4e96-9218-ca28a5174cf8" />

<img width="1760" height="1058" alt="download (1)" src="https://github.com/user-attachments/assets/805c19e3-0fb8-4126-af40-dd34aec35639" />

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
