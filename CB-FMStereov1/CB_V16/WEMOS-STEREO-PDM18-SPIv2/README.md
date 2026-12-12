# CB FM Stereo V16 on two WEMOS D1 minis

SPI v2 brings two-board reception to the PDM18 WEMOS duo. The **controller (COM28)** connects to V16v6 over USB and handles audio processing. The **radio (COM27)** captures raw I/Q in receive mode and drives the two RF NCOs in transmit mode. This folder contains the sources for the bench-tested **RAW320 RX3** firmware pair.

## What changed from v1

| | SPI v1.1 | SPI v2 (RAW320 RX3) |
| --- | --- | --- |
| USB and Web Serial on this bench | COM27 controller | **COM28 controller** |
| RF reception | The controller acquired I/Q with the ESP8266 hardware estimator and decoded FM. | The radio averages raw I/Q samples and sends timestamped blocks over SPI. The controller reconstructs and demodulates the signal. |
| Stereo and RDS reception | The controller ran the stereo and RDS DSP on its own captures. | A 63-tap half-band filter converts the discriminator output to the 120 kS/s FM multiplex. The stereo difference gain is recalibrated in HQ, and the filter preserves more level near the 57 kHz RDS subcarrier. |
| RF transmission | COM28 transmitted the controller's SPI multiplex in PDM18 by default. | COM27 transmits the same 120 kS/s SPI multiplex format in PDM18. |
| Clock and mode changes | Both boards boosted to about 320 MHz for TX. Fast RX already used about 320 MHz on the controller. | Both boards qualify their 320 MHz clocks against the crystal at startup and keep that profile through standby, RX and TX. Short serial commands can wait in a queue while the SPI link returns to RX. |

[WEMOS SPI v1.1 release](../WEMOS-STEREO-PDM18-SPIv1/)

## 1. Flash both boards

Flash each board over its own USB connection with the shared 5 V jumper removed. The COM numbers are from the test bench. Use the ports assigned to your two boards.

| Board on the bench | Role | Arduino sketch |
| --- | --- | --- |
| COM28 | USB controller and audio DSP | [Controller sketch](firmware/WemosV16StereoFrontendPdm18Spi/WemosV16StereoFrontendPdm18Spi.ino) |
| COM27 | Raw I/Q receiver and PDM18 transmitter | [Radio sketch](firmware/WemosPdmSweepPacedStereoSpi/WemosPdmSweepPacedStereoSpi.ino) |

The supplied V16 snapshot contains both sketches. Build and upload the matching pair to the two boards. If you already have the matching prebuilt binaries, the original flash commands below write each image at `0x0`.

| Matching RAW320 RX3 image | SHA-256 |
| --- | --- |
| `COM28-WemosV16StereoFrontendPdm18Spi.bin` | `88ccaecd80eb235a5889c02a88eefd12e0ee9dfec093f4c550cc1e21c17301b7` |
| `COM27-WemosPdmSweepPacedStereoSpi.bin` | `90744c1a7e0c68dad41226f00eeb203a767acc4e30c9147cb9fb6b28e801ea22` |

To build from source, use **ESP8266 Arduino core 3.1.2** and open each `.ino` in its sketch folder. Select **LOLIN(WEMOS) D1 R2 & mini**, **160 MHz**, **4 MB flash with a 1 MB filesystem**, **48 KB IRAM / 16 KB cache**, and **DIO at 40 MHz**. The 160 MHz menu setting is the boot configuration. Firmware applies the experimental 320 MHz profile after checking the clock.

```text
arduino-cli compile --fqbn esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816 firmware/WemosV16StereoFrontendPdm18Spi
arduino-cli compile --fqbn esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816 firmware/WemosPdmSweepPacedStereoSpi
```

## 2. Wire the SPI link and USB power

![WEMOS SPI wiring between the COM28 controller and COM27 radio, with common ground and optional single-USB power](images/wemos-spi-single-usb-wiring.png)

| Signal | COM28 controller | COM27 radio | Direction |
| --- | --- | --- | --- |
| SCK | D5 / GPIO14 | D5 / GPIO14 | Controller → radio |
| MOSI | D7 / GPIO13 | D7 / GPIO13 | Controller → radio |
| MISO | D6 / GPIO12 | D6 / GPIO12 | Radio → controller |
| CS | D1 / GPIO5 | D8 / GPIO15 | Controller → radio |
| Ground | G / GND | G / GND | Common |
| Optional shared power | 5V / VBUS | 5V / VBUS | Controller → radio |

The SPI lines use **3.3 V logic**. Keep the radio's **D8 low at reset**. If upgrading a wired v1 duo, the pin assignments stay the same by role. If you keep each physical board on its old COM port when swapping roles, move the chip-select wire so it still runs from **controller D1 to radio D8**. Remove the old D4–D7 jumper if converting a UART build.

The benchmarks used two USB cables, common ground and no shared 5 V jumper. For a single-USB setup, use the controller's data cable and connect the two 5V pins only with the radio's USB unplugged. Check that the USB source, cable and controller board can supply both WEMOS boards. Remove the 5 V jumper before plugging in a second USB cable.

## 3. Use the V16 host page

Open the existing V16v6 page in a browser with Web Serial support. Connect to the **controller on COM28 at 1,500,000 baud** and select **HQ** for the receive profile measured here. The radio's optional USB diagnostics run on COM27 at 115,200 baud. [CB_FM_STEREO-Universal16v6.html](../CB_FM_STEREO-Universal16v6.html)

![Transmit and receive tasks across the V16v6 host, COM28 controller and COM27 radio](images/wemos-spi-task-split.png)

- **Transmit.** The controller receives 36 kS/s stereo PCM12 in `PCMT` frames, builds the FM stereo multiplex with transmit precompensation, and sends signed 16-bit multiplex samples at 120 kS/s over SPI. The radio uses the paced PDM18, third-order modulator to update the two RF NCOs.
- **Receive.** The radio captures 2,048 raw words at 80 MS/s in 25.6 µs bursts with a minimum 30 µs start-to-start interval. Each block carries eight signed 8-bit I/Q pairs derived from 16 coherent raw measurements per pair, a timestamp and a CRC-16. The controller reads the blocks over 10 MHz SPI, reconstructs I/Q on a 240 kS/s grid, performs FM discrimination and filters down to the 120 kS/s multiplex.
- **Audio and RDS.** The controller applies the HQ stereo difference gain before PCM output. It sends 40 kS/s stereo PCM12 and 5 kS/s RDS I/Q in V16v6 `PCMR` frames. The browser's RDS worker decodes PI, PS and RadioText.

## Receive benchmark

![Stereo separation and 1 kHz SINAD for the SPI v2 WEMOS duo and ESP32-C5 under the same RF test conditions](images/wemos-spi-stereo-benchmark.png)

A HackRF transmitted the same FM stereo test signal at **2,442.3125 MHz** to both receivers simultaneously. VGA 24 and VGA 12 are source gain settings. Stereo separation is the median across isolated-channel tones at 1, 4, 8 and 14 kHz. The raw 1 kHz SINAD averages the left and right channels in a 30 Hz–15 kHz measurement band.

| Measure | WEMOS SPI v2 | ESP32-C5 |
| --- | ---: | ---: |
| Stereo separation, VGA 24 | **47.5 dB** | 31.1 dB |
| Stereo separation, VGA 12 | **45.9 dB** | 31.3 dB |
| 1 kHz SINAD, VGA 24 | 19.0 dB | **28.6 dB** |
| 1 kHz SINAD, VGA 12 | 14.1 dB | **15.5 dB** |

At VGA 12, the two silent passages measured 1.5–2.8 dB lower on the WEMOS duo relative to its 1 kHz reference tone.

The WEMOS lost 445–476 I/Q blocks out of approximately 463,000 per run and reported zero SPI CRC failures.

In a separate test at **2,442.064 MHz**, the V16v6 worker decoded PI `52A1`, PS `RAW320FM` and RadioText `WEMO RAW320 RDS LAB` from the stronger capture.

| RDS condition | WEMOS SPI v2 | ESP32-C5 |
| --- | --- | --- |
| VGA 24 | 63 valid groups, PI + PS + RadioText | 89 valid groups, PI + PS + RadioText |
| VGA 12 | 6 valid groups, PI | 39 valid groups, PI + PS + RadioText |

## Transmit benchmark

The paired HackRF test compared the release against the preceding **RAW320 RX2** build using identical PCM input at **2,442.3125 MHz**, **APWR 110** and a 12-second program. The public v1.1 README records a separate 45-second test.

| Measure | RAW320 RX2 | SPI v2 (RAW320 RX3) |
| --- | ---: | ---: |
| Median stereo separation | 58.33 dB | 58.85 dB |
| Median wanted-channel stereo SINAD | 22.498 dB | 22.493 dB |

The release processed all **4,000 PCM frames** into **1,440,000 MPX samples** with zero missing samples, underruns or protocol faults reported. It passed **12 of 12 mode-transition tests**, including PTT release and automatic return to `PCMR` reception.

## Credits and license

The WEMOS duo builds on the ESP8266 PDM13 K2 V2 transmitter and the ESP32-C6 V3 stereo/RDS DSP from kaboom748's ESP-AnalogRadio project. The hardware artwork is illustrative. [ESP-AnalogRadio V16](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/CB-FMStereov1/CB_V16) · [GNU General Public License v3](../../../LICENSE)

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

# CB FM Stereo V16 on two WEMOS D1 minis

SPI v2 brings two-board reception to the PDM18 WEMOS duo. The **controller (COM28)** connects to V16v6 over USB and handles audio processing. The **radio (COM27)** captures raw I/Q in receive mode and drives the two RF NCOs in transmit mode. This release packages the bench-tested **RAW320 RX3** firmware pair.

## What changed from v1

| | SPI v1.1 | SPI v2 (RAW320 RX3) |
| --- | --- | --- |
| USB and Web Serial on this bench | COM27 controller | **COM28 controller** |
| RF reception | The controller acquired I/Q with the ESP8266 hardware estimator and decoded FM. | The radio averages raw I/Q samples and sends timestamped blocks over SPI. The controller reconstructs and demodulates the signal. |
| Stereo and RDS reception | The controller ran the stereo and RDS DSP on its own captures. | A 63-tap half-band filter converts the discriminator output to the 120 kS/s FM multiplex. The stereo difference gain is recalibrated in HQ, and the filter preserves more level near the 57 kHz RDS subcarrier. |
| RF transmission | COM28 transmitted the controller's SPI multiplex in PDM18 by default. | COM27 transmits the same 120 kS/s SPI multiplex format in PDM18. |
| Clock and mode changes | Both boards boosted to about 320 MHz for TX. Fast RX already used about 320 MHz on the controller. | Both boards qualify their 320 MHz clocks against the crystal at startup and keep that profile through standby, RX and TX. Short serial commands can wait in a queue while the SPI link returns to RX. |

[WEMOS SPI v1.1 release](../WEMOS-STEREO-PDM18-SPIv1/)

## 1. Flash both boards

Flash each board over its own USB connection with the shared 5 V jumper removed. The COM numbers are from the test bench. Use the ports assigned to your two boards.

| Board | Role | Prebuilt firmware | Arduino sketch |
| --- | --- | --- | --- |
| COM28 | USB controller and audio DSP | [Controller binary](bin/COM28-WemosV16StereoFrontendPdm18Spi.bin) | [Controller source](firmware/WemosV16StereoFrontendPdm18Spi/) |
| COM27 | RAW I/Q receiver and PDM18 transmitter | [Radio binary](bin/COM27-WemosPdmSweepPacedStereoSpi.bin) | [Radio source](firmware/WemosPdmSweepPacedStereoSpi/) |

Run the esptool 5.x commands from this folder. Both images flash at `0x0`. [SHA-256 checksums](SHA256SUMS.txt)

```text
esptool --chip esp8266 --port COM28 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/COM28-WemosV16StereoFrontendPdm18Spi.bin
esptool --chip esp8266 --port COM27 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/COM27-WemosPdmSweepPacedStereoSpi.bin
```

To build from source, use **ESP8266 Arduino core 3.1.2** and open each `.ino` in its sketch folder. Select **LOLIN(WEMOS) D1 R2 & mini**, **160 MHz**, **4 MB flash with a 1 MB filesystem**, **48 KB IRAM / 16 KB cache**, and **DIO at 40 MHz**. The 160 MHz menu setting is the boot configuration. Firmware applies the experimental 320 MHz profile after checking the clock.

```text
arduino-cli compile --fqbn esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816 firmware/WemosV16StereoFrontendPdm18Spi
arduino-cli compile --fqbn esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816 firmware/WemosPdmSweepPacedStereoSpi
```

## 2. Wire the SPI link and USB power

![WEMOS SPI wiring between the COM28 controller and COM27 radio, with common ground and optional single-USB power](images/wemos-spi-single-usb-wiring.png)

| Signal | COM28 controller | COM27 radio | Direction |
| --- | --- | --- | --- |
| SCK | D5 / GPIO14 | D5 / GPIO14 | Controller → radio |
| MOSI | D7 / GPIO13 | D7 / GPIO13 | Controller → radio |
| MISO | D6 / GPIO12 | D6 / GPIO12 | Radio → controller |
| CS | D1 / GPIO5 | D8 / GPIO15 | Controller → radio |
| Ground | G / GND | G / GND | Common |
| Optional shared power | 5V / VBUS | 5V / VBUS | Controller → radio |

The SPI lines use **3.3 V logic**. Keep the radio's **D8 low at reset**. If upgrading a wired v1 duo, the pin assignments stay the same by role. If you keep each physical board on its old COM port when swapping roles, move the chip-select wire so it still runs from **controller D1 to radio D8**. Remove the old D4–D7 jumper if converting a UART build.

The benchmarks used two USB cables, common ground and no shared 5 V jumper. For a single-USB setup, use the controller's data cable and connect the two 5V pins only with the radio's USB unplugged. Check that the USB source, cable and controller board can supply both WEMOS boards. Remove the 5 V jumper before plugging in a second USB cable.

## 3. Use the V16 host page

Open the existing V16v6 page in a browser with Web Serial support. Connect to the **controller on COM28 at 1,500,000 baud** and select **HQ** for the receive profile measured here. The radio's optional USB diagnostics run on COM27 at 115,200 baud. [CB_FM_STEREO-Universal16v6.html](../CB_FM_STEREO-Universal16v6.html)

![Transmit and receive tasks across the V16v6 host, COM28 controller and COM27 radio](images/wemos-spi-task-split.png)

- **Transmit.** The controller receives 36 kS/s stereo PCM12 in `PCMT` frames, builds the FM stereo multiplex with transmit precompensation, and sends signed 16-bit multiplex samples at 120 kS/s over SPI. The radio uses the paced PDM18, third-order modulator to update the two RF NCOs.
- **Receive.** The radio captures 2,048 raw words at 80 MS/s in 25.6 µs bursts with a minimum 30 µs start-to-start interval. Each block carries eight signed 8-bit I/Q pairs derived from 16 coherent raw measurements per pair, a timestamp and a CRC-16. The controller reads the blocks over 10 MHz SPI, reconstructs I/Q on a 240 kS/s grid, performs FM discrimination and filters down to the 120 kS/s multiplex.
- **Audio and RDS.** The controller applies the HQ stereo difference gain before PCM output. It sends 40 kS/s stereo PCM12 and 5 kS/s RDS I/Q in V16v6 `PCMR` frames. The browser's RDS worker decodes PI, PS and RadioText.

## Receive benchmark

![Stereo separation and 1 kHz SINAD for the SPI v2 WEMOS duo and ESP32-C5 under the same RF test conditions](images/wemos-spi-stereo-benchmark.png)

A HackRF transmitted the same FM stereo test signal at **2,442.3125 MHz** to both receivers simultaneously. VGA 24 and VGA 12 are source gain settings. Stereo separation is the median across isolated-channel tones at 1, 4, 8 and 14 kHz. The raw 1 kHz SINAD averages the left and right channels in a 30 Hz–15 kHz measurement band.

| Measure | WEMOS SPI v2 | ESP32-C5 |
| --- | ---: | ---: |
| Stereo separation, VGA 24 | **47.5 dB** | 31.1 dB |
| Stereo separation, VGA 12 | **45.9 dB** | 31.3 dB |
| 1 kHz SINAD, VGA 24 | 19.0 dB | **28.6 dB** |
| 1 kHz SINAD, VGA 12 | 14.1 dB | **15.5 dB** |

At VGA 12, the two silent passages measured 1.5–2.8 dB lower on the WEMOS duo relative to its 1 kHz reference tone.

In a separate test at **2,442.064 MHz**, the V16v6 worker decoded PI `52A1`, PS `RAW320FM` and RadioText `WEMO RAW320 RDS LAB` from the stronger capture.

| RDS condition | WEMOS SPI v2 | ESP32-C5 |
| --- | --- | --- |
| VGA 24 | 63 valid groups, PI + PS + RadioText | 89 valid groups, PI + PS + RadioText |
| VGA 12 | 6 valid groups, PI | 39 valid groups, PI + PS + RadioText |

## Transmit benchmark

The paired HackRF test compared the release against the preceding **RAW320 RX2** build using identical PCM input at **2,442.3125 MHz**, **APWR 110** and a 12-second program. The public v1.1 README records a separate 45-second test.

| Measure | RAW320 RX2 | SPI v2 (RAW320 RX3) |
| --- | ---: | ---: |
| Median stereo separation | 58.33 dB | 58.85 dB |
| Median wanted-channel stereo SINAD | 22.498 dB | 22.493 dB |

The release processed all **4,000 PCM frames** into **1,440,000 MPX samples** with zero missing samples, underruns or protocol faults reported. It passed **12 of 12 mode-transition tests**, including PTT release and automatic return to `PCMR` reception.

## Credits and license

The WEMOS duo builds on the ESP8266 PDM13 K2 V2 transmitter and the ESP32-C6 V3 stereo/RDS DSP from kaboom748's ESP-AnalogRadio project. The hardware artwork is illustrative. [ESP-AnalogRadio V16](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/CB-FMStereov1/CB_V16) · [GNU General Public License v3](LICENSE)


</details>
