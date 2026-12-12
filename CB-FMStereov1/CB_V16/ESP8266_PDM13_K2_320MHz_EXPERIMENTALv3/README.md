# ESP8266 V3 · Single-WEMOS FM stereo firmware

V3 is the optimized single-board release of the ESP8266 PDM13 K2 V2 firmware for CB FM Stereo V16. It runs on one WEMOS D1 mini, defaults to PDM13, and runs at approximately 320 MHz during transmission on the tested board. Use [Universal16v6](../CB_FM_STEREO-Universal16v6.html) over USB at 1,500,000 bit/s. One board handles the serial audio stream, the FM stereo multiplex, and RF transmission. The later solo RAW V4 bench tests also use V3 as the receive reference.

## Changes from V2

| Part | Original V2 | V3 |
| --- | --- | --- |
| Stereo resampling, 36 to 120 kS/s | 6-tap polyphase FIR | 14-tap polyphase FIR, computed in assembly across three PDM slots |
| Stereo difference (L−R) | V2 precompensation | Same precompensation structure, with the high-frequency shelf and L−R gain recalibrated for the new filter |
| RF modulation | PDM13, K2, second-order MASH, paired RF NCO writes | Same modulator, with both NCO writes issued back-to-back in the same PDM update |

V3 uses the same serial audio commands and returns to PCMR reception after transmission. A single USB connection supplies power and carries audio and commands. The firmware needs no second board or SPI link.

## Transmit benchmark

The original V2 and V3 were tested on the same WEMOS and HackRF Pro setup at 2,442.3125 MHz. Each run used the same 45-second program and transmit power setting. The V3 column shows the range across two runs. Stereo separation was measured from 1 to 14 kHz.

| Measurement | V2 | V3 |
| --- | ---: | ---: |
| Median stereo separation | 55.0 dB | 57.3 to 60.3 dB |
| Lowest measured stereo separation | 45.8 dB | 52.3 to 54.2 dB |
| 22 kHz multiplex image with a 14 kHz mono tone | −31.4 dBr | −51.5 to −48.8 dBr |
| Decoded silence, left channel, relative to 1 kHz | −31.1 dBr | −30.6 to −29.5 dBr |
| Decoded silence, right channel, relative to 1 kHz | −28.5 dBr | −28.3 to −27.2 dBr |

Both V3 runs transmitted all 15,000 PCM frames without a missed PDM slot or an audio underrun during the program. The 22 kHz image dropped by about 17 to 20 dB.

## Flash and use

Connect the WEMOS to the computer by USB. Replace `COM27` with your board's serial port. This checkout includes the sketch. If you already have the tested binary from the historical release, use this esptool 5.x command from its release folder. Otherwise, build and upload the sketch below.

```sh
esptool --chip esp8266 --port COM27 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/ESP8266_PDM13_K2_320MHz_V3.bin
```

Open the existing V16 HTML in a browser that supports Web Serial and select the board's port. PDM13 is selected at startup.

Historical tested image `bin/ESP8266_PDM13_K2_320MHz_V3.bin`, SHA-256 `90d26e401bdb7d534c252175dc2bfc9bd60dfbc3b87e1dcebec2a8e13a0e2734`.

## Build from source

Open [WemosV16SoloOpt.ino](firmware/WemosV16SoloOpt/WemosV16SoloOpt.ino) in the Arduino IDE with ESP8266 Arduino core 3.1.2. Select **LOLIN(WEMOS) D1 R2 & mini**, **160 MHz CPU**, **4 MB flash with a 1 MB filesystem**, **48 KB IRAM / 16 KB cache**, and **DIO at 40 MHz**. The firmware raises the CPU clock at runtime.

Arduino board identifier `esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816`

## Credits and license

V3 is based on the ESP8266 PDM13 K2 V2 firmware from ESP-AnalogRadio. The stereo and RDS receiver code is adapted from the project's ESP32-C6 V3 implementation. [Upstream project](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/CB-FMStereov1/CB_V16) · [GNU General Public License version 3](../../../LICENSE)

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

# ESP8266 V3 · Single-WEMOS FM stereo firmware

V3 is the optimized single-board release of the ESP8266 PDM13 K2 V2 firmware for CB FM Stereo V16. It runs on one WEMOS D1 mini, defaults to PDM13, and runs at approximately 320 MHz during transmission on the tested board. Use the existing `CB_FM_STEREO-Universal16v6.html` page over USB. One board handles the serial audio stream, the FM stereo multiplex, and RF transmission.

## Changes from V2

| Part | Original V2 | V3 |
| --- | --- | --- |
| Stereo resampling, 36 to 120 kS/s | 6-tap polyphase FIR | 14-tap polyphase FIR, computed in assembly across three PDM slots |
| Stereo difference (L−R) | V2 precompensation | Same precompensation structure, with the high-frequency shelf and L−R gain recalibrated for the new filter |
| RF modulation | PDM13, K2, second-order MASH, paired RF NCO writes | Same modulator, with both NCO writes issued back-to-back in the same PDM update |

V3 uses the same serial audio commands and returns to PCMR reception after transmission. A single USB connection supplies power and carries audio and commands. The firmware needs no second board or SPI link.

## Transmit benchmark

The original V2 and V3 were tested on the same WEMOS and HackRF Pro setup at 2,442.3125 MHz. Each run used the same 45-second program and transmit power setting. The V3 column shows the range across two runs. Stereo separation was measured from 1 to 14 kHz.

| Measurement | V2 | V3 |
| --- | ---: | ---: |
| Median stereo separation | 55.0 dB | 57.3 to 60.3 dB |
| Lowest measured stereo separation | 45.8 dB | 52.3 to 54.2 dB |
| 22 kHz multiplex image with a 14 kHz mono tone | −31.4 dBr | −51.5 to −48.8 dBr |
| Decoded silence, left channel, relative to 1 kHz | −31.1 dBr | −30.6 to −29.5 dBr |
| Decoded silence, right channel, relative to 1 kHz | −28.5 dBr | −28.3 to −27.2 dBr |

Both V3 runs transmitted all 15,000 PCM frames without a missed PDM slot or an audio underrun during the program. The 22 kHz image dropped by about 17 to 20 dB.

## Flash and use

Connect the WEMOS to the computer by USB. Replace `COM27` with your board's serial port. Run this command from the release folder with esptool 5.x.

```sh
esptool --chip esp8266 --port COM27 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/ESP8266_PDM13_K2_320MHz_V3.bin
```

Open the existing V16 HTML in a browser that supports Web Serial and select the board's port. PDM13 is selected at startup.

[Tested firmware binary](bin/ESP8266_PDM13_K2_320MHz_V3.bin) SHA-256 `90d26e401bdb7d534c252175dc2bfc9bd60dfbc3b87e1dcebec2a8e13a0e2734`

## Build from source

Open [WemosV16SoloOpt.ino](firmware/WemosV16SoloOpt/WemosV16SoloOpt.ino) in the Arduino IDE with ESP8266 Arduino core 3.1.2. Select **LOLIN(WEMOS) D1 R2 & mini**, **160 MHz CPU**, **4 MB flash with a 1 MB filesystem**, **48 KB IRAM / 16 KB cache**, and **DIO at 40 MHz**. The firmware raises the CPU clock at runtime.

Arduino board identifier `esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816`

## Credits and license

V3 is based on the ESP8266 PDM13 K2 V2 firmware from ESP-AnalogRadio. The stereo and RDS receiver code is adapted from the project's ESP32-C6 V3 implementation. [Upstream project](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/CB-FMStereov1/CB_V16) · [GNU General Public License version 3](LICENSE)


</details>
