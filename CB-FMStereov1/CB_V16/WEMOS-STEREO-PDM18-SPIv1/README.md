# CB FM Stereo V16 on two WEMOS D1 minis, SPI v1.1

SPI firmware v1.1 splits the ESP8266 stereo FM radio across two WEMOS D1 mini boards. The controller **COM27** connects to the V16 browser interface, handles FM reception, and builds the transmit multiplex. The modulator **COM28** receives the multiplex over SPI and uses **PDM18** by default. Use [SPI v2](../WEMOS-STEREO-PDM18-SPIv2/) for raw I/Q reception on the second board.

## 1. Flash both boards

Flash the boards separately before connecting the shared 5 V jumper. **COM27** and **COM28** are the names used on the test bench. Substitute the serial ports assigned by your computer.

| Board | Role | Arduino sketch |
| --- | --- | --- |
| COM27 | USB controller and FM receiver | [Controller source](firmware/WemosV16StereoFrontendPdm18Spi/) |
| COM28 | PDM18 RF modulator | [Modulator source](firmware/WemosPdmSweepPacedStereoSpi/) |

To build from source, use the **ESP8266 Arduino core 3.1.2** and open each `.ino` in its own sketch folder. Select **LOLIN(WEMOS) D1 R2 & mini**, **160 MHz**, **4 MB flash with a 1 MB filesystem**, **48 KB IRAM / 16 KB cache**, and **DIO at 40 MHz**. The firmware switches both boards to approximately 320 MHz during transmission. The matching board identifier is `esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816`.

Upload each compiled sketch to its assigned board in Arduino IDE. The archive supplies source for v1.1. If you previously obtained the exact v1.1 images, the original esptool commands and binary names use address `0x0`.

## 2. Wire the SPI link and USB power

![Single-USB WEMOS D1 mini wiring diagram with SPI, common ground and shared 5 V power](images/wemos-spi-single-usb-wiring.png)

| Connection | COM27 controller | COM28 modulator | Direction |
| --- | --- | --- | --- |
| SCK | D5 / GPIO14 | D5 / GPIO14 | COM27 → COM28 |
| MOSI | D7 / GPIO13 | D7 / GPIO13 | COM27 → COM28 |
| MISO | D6 / GPIO12 | D6 / GPIO12 | COM28 → COM27 |
| CS | D1 / GPIO5 | D8 / GPIO15 | COM27 → COM28 |
| Ground | G / GND | G / GND | Common |
| Optional shared power | 5V / VBUS | 5V / VBUS | COM27 → COM28 |

The bench used two USB cables, common ground and no 5 V jumper. For the optional single-USB configuration, use **one USB data cable from the computer to the controller** and leave the modulator's USB unplugged while the 5 V jumper is installed. **Remove the 5 V jumper before connecting a second USB cable** for flashing or diagnostics. Verify that the controller's 5 V rail and USB source and cable can supply both boards. The single-USB power layout follows the LOLIN D1 mini schematics. [LOLIN v3 schematic](https://www.wemos.cc/en/latest/_static/files/sch_d1_mini_v3.0.0.pdf) · [LOLIN v4 schematic](https://www.wemos.cc/en/latest/_static/files/sch_d1_mini_v4.0.0.pdf)

SPI signals use **3.3 V logic**. COM28’s **D8 must stay low at reset**. Connect it to COM27 D1 for chip select. Remove the old D4–D7 UART jumper if you are converting a UART build.

## 3. Use the V16 host page

Open [CB_FM_STEREO-Universal16v6.html](../CB_FM_STEREO-Universal16v6.html) in a browser with Web Serial support. Select the controller's serial port (**COM27** on this bench) at **1,500,000 baud**. That connection carries control commands, transmit audio and received audio. The modulator's separate diagnostic port runs at 115,200 baud.

![COM27 prepares the FM multiplex and decodes incoming FM, while COM28 handles PDM18 RF transmission](images/wemos-spi-task-split.png)

- **Transmit.** COM27 resamples the 36 kS/s stereo PCM, builds the FM stereo multiplex, and applies the V2 precompensation. SPI transfers the 16-bit multiplex at 120 kS/s. COM28 checks and acknowledges each block, generates PDM18, and updates the two NCOs back-to-back.
- **Receive.** COM27 demodulates the incoming FM signal and sends 40 kS/s stereo PCMR to the host over USB. COM28 waits for the next transmit session.

## Transmit benchmark

![Stereo separation and 22 kHz spur level for ESP8266 V2, the WEMOS duo SPI v1.1, and ESP32-C5 V4](images/wemos-spi-stereo-benchmark.png)

| Transmitter | Median stereo separation | 22 kHz spur with a 14 kHz mono tone |
| --- | ---: | ---: |
| ESP8266 V2, PDM13 | 54.28 dB | −31.32 dBr |
| WEMOS duo SPI v1.1, PDM18 | **57.10 dB** | **−66.39 dBr** |
| ESP32-C5 V4, PDM16 | 50.69 dB | −47.61 dBr |

Each 45-second run used the same test program on 2,442.3125 MHz and the same HackRF Pro capture settings. The duo’s received RF level at the HackRF was about 13.0 dB below the V2 and 12.5 dB below the C5, with comparable 1 kHz mono deviation. The results describe the transmitted FM signal under those bench conditions. In the v1.1 run after a cold restart, the duo transmitted all 15,000 input frames and returned to PCMR receive mode.

## Original build notes

<img width="820" height="738" alt="Original WEMOS SPI v1.1 build screenshot from December 10, 2026" src="https://github.com/user-attachments/assets/db372142-ba0d-4e08-ad1e-3420c33076ed" />

"Disons que la station de Radio a un ratio de qualité/prix vraiment haut pour son prix............ -_-"  
"C pas parfait mais c potable en t_______k"

<img width="463" height="362" alt="Original low-cost setup screenshot from December 10, 2026" src="https://github.com/user-attachments/assets/552c2b37-6f37-4a9c-854f-ce0253d52668" />

The second image illustrates the low-cost build. Prices and availability vary.

## Credits and license

This firmware adapts the ESP8266 PDM13 K2 V2 transmitter and the ESP32-C6 V3 stereo/RDS receiver DSP from ESP-AnalogRadio. The source headers specify GNU General Public License v3 or later. Hardware photographs in the diagrams are generated illustrations. [ESP-AnalogRadio](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/CB-FMStereov1/CB_V16) · [GPL license text](../../../LICENSE)

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

<img width="820" height="738" alt="Capture d’écran 2026-12-10 191756" src="https://github.com/user-attachments/assets/db372142-ba0d-4e08-ad1e-3420c33076ed" />
"Disons que la station de Radio a un ratio de qualité/prix vraiment haut pour son prix............ -_-"
"C pas parfait mais c potable en t_______k"


<img width="463" height="362" alt="Capture d’écran 2026-12-10 174309" src="https://github.com/user-attachments/assets/552c2b37-6f37-4a9c-854f-ce0253d52668" />
Very cheap ? :)

# CB FM Stereo V16 on two WEMOS D1 minis

SPI firmware v1.1 splits the ESP8266 stereo FM radio across two WEMOS D1 mini boards. The controller **COM27** connects to the V16 browser interface, handles FM 
reception, and builds the transmit multiplex. The modulator **COM28** receives the multiplex over SPI and transmits RF in **PDM18** at startup. This is the single-receiver release.

## 1. Flash both boards

Flash the boards separately before connecting the shared 5 V jumper. **COM27** and **COM28** are the names used on the test bench. Substitute the serial ports assigned by your computer.

| Board | Role | Prebuilt firmware | Arduino sketch |
| --- | --- | --- | --- |
| COM27 | USB controller and FM receiver | [COM27 binary](bin/COM27-WemosV16StereoFrontendPdm18Spi.bin) | [COM27 source](firmware/WemosV16StereoFrontendPdm18Spi/) |
| COM28 | PDM18 RF modulator | [COM28 binary](bin/COM28-WemosPdmSweepPacedStereoSpi.bin) | [COM28 source](firmware/WemosPdmSweepPacedStereoSpi/) |

The prebuilt images go at flash address `0x0`. Run these commands from the repository root with esptool 5.x. The file hashes are recorded in [SHA256SUMS.txt](SHA256SUMS.txt).

```text
esptool --chip esp8266 --port COM28 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/COM28-WemosPdmSweepPacedStereoSpi.bin
esptool --chip esp8266 --port COM27 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/COM27-WemosV16StereoFrontendPdm18Spi.bin
```

To build from source, use the **ESP8266 Arduino core 3.1.2** and open each `.ino` in its own sketch folder. Select **LOLIN(WEMOS) D1 R2 & mini**, **160 MHz**, **4 MB flash with a 1 MB filesystem**, **48 KB IRAM / 16 KB cache**, and **DIO at 40 MHz**. The firmware switches both boards to approximately 320 MHz during transmission. The matching board identifier is `esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816`.

## 2. Wire the SPI link and USB power

![Single-USB WEMOS D1 mini wiring diagram with SPI, common ground and shared 5 V power](images/wemos-spi-single-usb-wiring.png)

| Connection | COM27 controller | COM28 modulator | Direction |
| --- | --- | --- | --- |
| SCK | D5 / GPIO14 | D5 / GPIO14 | COM27 → COM28 |
| MOSI | D7 / GPIO13 | D7 / GPIO13 | COM27 → COM28 |
| MISO | D6 / GPIO12 | D6 / GPIO12 | COM28 → COM27 |
| CS | D1 / GPIO5 | D8 / GPIO15 | COM27 → COM28 |
| Ground | G / GND | G / GND | Common |
| Shared power | 5V / VBUS | 5V / VBUS | COM27 → COM28 |

Use **one USB data cable from the computer to COM27**. With the 5 V jumper installed, leave COM28’s USB unplugged. **Remove the 5 V jumper before connecting a second USB cable** for flashing or diagnostics. Verify that COM27’s 5 V rail and the USB source and cable can supply both boards. The single-USB power layout follows the LOLIN D1 mini schematics. The bench tests used separate USB power for both boards. [LOLIN v3 schematic](https://www.wemos.cc/en/latest/_static/files/sch_d1_mini_v3.0.0.pdf) · [LOLIN v4 schematic](https://www.wemos.cc/en/latest/_static/files/sch_d1_mini_v4.0.0.pdf)

SPI signals use **3.3 V logic**. COM28’s **D8 must stay low at reset**. Connect it to COM27 D1 for chip select. Remove the old D4–D7 UART jumper if you are converting a UART build.

## 3. Use the V16 host page

Open `CB_FM_STEREO-Universal16v6.html` from your existing CB FM Stereo V16 setup in a browser with Web Serial support. Select the serial port for **COM27**. That connection carries control commands, transmit audio, and received audio. COM28’s separate diagnostic port runs at 115,200 baud when used for troubleshooting.

![COM27 prepares the FM multiplex and decodes incoming FM, while COM28 handles PDM18 RF transmission](images/wemos-spi-task-split.png)

- **Transmit.** COM27 resamples the 36 kS/s stereo PCM, builds the FM stereo multiplex, and applies the V2 precompensation. SPI transfers the 16-bit multiplex at 120 kS/s. COM28 checks and acknowledges each block, generates PDM18, and updates the two NCOs back-to-back.
- **Receive.** COM27 demodulates the incoming FM signal and sends 40 kS/s stereo PCMR to the host over USB. COM28 waits for the next transmit session.

## Transmit benchmark

![Stereo separation and 22 kHz spur level for ESP8266 V2, the WEMOS duo SPI v1.1, and ESP32-C5 V4](images/wemos-spi-stereo-benchmark.png)

| Transmitter | Median stereo separation | 22 kHz spur with a 14 kHz mono tone |
| --- | ---: | ---: |
| ESP8266 V2, PDM13 | 54.28 dB | −31.32 dBr |
| WEMOS duo SPI v1.1, PDM18 | **57.10 dB** | **−66.39 dBr** |
| ESP32-C5 V4, PDM16 | 50.69 dB | −47.61 dBr |

Each 45-second run used the same test program on 2,442.3125 MHz and the same HackRF Pro capture settings. The duo’s received RF level at the HackRF was about 13.0 dB below the V2 and 12.5 dB below the C5, with comparable 1 kHz mono deviation. The results describe the transmitted FM signal under those bench conditions. In the v1.1 run after a cold restart, the duo transmitted all 15,000 input frames and returned to PCMR receive mode.

## Credits and license

This firmware adapts the ESP8266 PDM13 K2 V2 transmitter and the ESP32-C6 V3 stereo/RDS receiver DSP from [ESP-AnalogRadio](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/CB-FMStereov1/CB_V16). See [LICENSE](LICENSE) for the GNU General Public License v3. Hardware photographs in the diagrams are generated illustrations.


</details>
