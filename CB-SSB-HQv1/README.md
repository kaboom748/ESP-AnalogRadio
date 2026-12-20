<img width="951" height="744" alt="Capture d’écran 2026-12-20 095345" src="https://github.com/user-attachments/assets/208546d8-641b-4ea6-a9f0-2225c60c8dd5" />

# CB SSB Stereo · Universal V1

**A 2.4 GHz analog stereo radio using independent sidebands (ISB) on the Wemos ESP8266 and ESP32-C5.**

The two radios take turns transmitting and receiving. The two independent audio channels share a single carrier reference. The left channel occupies the lower sideband (**LSB**) and the right channel occupies the upper sideband (**USB**).

The front panel retains the controls from FM Stereo V14. **In HQ receive mode, the RDS display now shows synchronization status and frequency drift.** Both radios must use this project’s ISB mode to reproduce stereo. The frequency plan and synchronization signals are specific to this project.

| File to open | Purpose |
|---|---|
| [ESP8266v1/ESP8266v1.ino](ESP8266v1/ESP8266v1.ino) | Wemos D1 mini · firmware R13 (`OPEN13`) |
| [ESP32C5v1/ESP32C5v1.ino](ESP32C5v1/ESP32C5v1.ino) | ESP32-C5 · firmware R11 |
| [CB_SSB_STEREO-UniversalV1.html](CB_SSB_STEREO-UniversalV1.html) | Web Serial interface for both boards |

## Building with the Arduino IDE

Download the entire project folder. Keep each `.ino` file in its matching sketch folder. Include all the Wemos `.h` files and the C5’s `src/` subfolder. Each sketch supports both transmission and reception.

### 1. Install the board packages

In the Arduino IDE preferences, add the following addresses to **Additional Boards Manager URLs**, one per line.

```text
https://arduino.esp8266.com/stable/package_esp8266com_index.json
https://espressif.github.io/arduino-esp32/package_esp32_index.json
```

In **Boards Manager**, select the versions listed below. The firmware relies on internal radio functions specific to these versions.

| Board package | Version | Installation guide |
|---|---|---|
| esp8266 by ESP8266 Community | **3.1.2** | [ESP8266 Arduino Core](https://arduino-esp8266.readthedocs.io/en/3.1.2/installing.html) |
| esp32 by Espressif Systems | **3.3.12** | [Arduino-ESP32](https://docs.espressif.com/projects/arduino-esp32/en/latest/installing.html) |

### 2. Configure the Tools menu

| Setting | Wemos ESP8266 · 4 MB | ESP32-C5 · 8 MB |
|---|---|---|
| Board | `LOLIN(WEMOS) D1 R2 & mini` | `ESP32C5 Dev Module` |
| CPU Frequency | **160 MHz** | **240MHz (WiFi)** |
| MMU | **16KB cache + 48KB IRAM (IRAM)** | — |
| Flash Size | `4MB (FS:2MB OTA:~1019KB)` | `8MB (64Mb)` |
| Flash Mode / Frequency | DIO / 40 MHz, set by the board profile | DIO / 80 MHz |
| Partition Scheme | Included in Flash Size | `8M with spiffs (3MB APP/1.5MB SPIFFS)` |
| USB CDC On Boot | — | `Disabled` |
| PSRAM | — | `Disabled` |
| Upload Speed | **115200** | 115200 also works |

**Wemos.** R13 uses the same D1 mini board profile as the FM stereo firmware. Choose the MMU option labeled `(IRAM)` with no second heap. The profile automatically selects the NONOS SDK. The 4 MB flash layout with a 1 MB filesystem also works. The firmware runs at 160 MHz without overclocking.

**C5.** Board package 3.3.12 includes ESP-IDF 5.5.5. Use the connector wired to the board’s USB-to-UART bridge. The firmware communicates over UART0, with TX on GPIO 11 and RX on GPIO 12. On boards with two connectors, choose the one labeled UART.

### 3. Compile and upload

1. Open the board’s `.ino` file, select its board profile, and check the settings above.
2. Click **Verify**. To generate the `.bin` files, choose **Sketch → Export Compiled Binary**.
3. To install the firmware, disconnect the radio from the HTML page, close Serial Monitor, select the board’s port, and click **Upload**. On a new C5, this also installs the bootloader and partition table.
4. Switch board profiles and repeat these steps for the other board.

Use **115,200 baud** to program the Wemos. Once the firmware starts, the page automatically opens the serial port at **1,500,000 baud, 8N1** to stream audio.

<details>
<summary>Build with Arduino CLI from the project root</summary>

Install both board packages first. These commands compile and export the binaries without opening a serial port.

```sh
arduino-cli compile --fqbn "esp8266:esp8266:d1_mini:xtal=160,eesz=4M2M,mmu=4816,baud=115200" --export-binaries ESP8266v1
arduino-cli compile --fqbn "esp32:esp32:esp32c5:CPUFreq=240,FlashMode=dio,FlashFreq=80,FlashSize=8M,PartitionScheme=default_8MB,CDCOnBoot=default,PSRAM=disabled,DebugLevel=none,EraseFlash=none" --export-binaries ESP32C5v1
```

</details>

## First listening test

1. Open `CB_SSB_STEREO-UniversalV1.html` in Chrome or Edge on a desktop computer. Use one tab per radio and select the corresponding serial port with **PORT**.
2. Tune both radios to the same channel. Channel **07** is **2,442.3125 MHz**. Start with **RX Fine Tune = 0 Hz**, **SQ = 0**, and the **HQ** profile.
3. On a suitable RF test bench, hold **PTT** on one radio. The receiver can lock onto the two synchronization signals even during audio silence. Watch the RadioText line on the second radio.
4. Release **PTT** to return to receive mode. Switch roles to check the link in the other direction.

With `SQ = 0`, the receiver passes audio while searching. The green **RX** light means the receive audio path is open. Look for **ISB SYNC ACQUIRED** followed by drift readings to confirm that the receiver has locked onto both signals. **RX Stereo** controls left/right channel separation.

## How the transmitter combines stereo audio and synchronization signals

The browser sends 36,000 left/right sample pairs per second as signed 12-bit PCM. In `Dsp.h`, the firmware forms two quadrature components. The I component carries the sum `L + R` delayed by 255 samples. The Q component carries the Hilbert transform of `R − L`, computed with a 511-tap filter. This sign convention places the left channel below the center frequency and the right channel above it.

After interpolating by a factor of four, the firmware adds **two continuous synchronization signals** to the complex waveform at 144,000 I/Q pairs per second. The original audio in the browser remains unchanged. The receiver separates these two signals from the audio in the received waveform.

| Component | Frequency relative to the center frequency `fc` | Purpose |
|---|---|---|
| Center reference | `fc` | Provides the phase reference needed to separate the two sidebands. |
| Lower marker | `fc − 17,500 Hz` | Confirms correct tuning and helps track frequency when strong bass masks the center reference. |

The table shows the expected frequencies on **channel 07** with a 1 kHz tone on the left and a 3 kHz tone on the right, before any oscillator drift.

| Marker | Left · LSB | Center reference | Right · USB |
|---:|---:|---:|---:|
| 2,442,295,000 Hz | 2,442,311,500 Hz | 2,442,312,500 Hz | 2,442,315,500 Hz |

In [Dsp.h](ESP8266v1/Dsp.h), `render()` adds the equivalent of `768 + 480 × exp(−j 2π × 17500 × t)`, where `t` is time in seconds. The values 768 and 480 are internal amplitudes before gain and quantization. They do not indicate RF power in dBm.

On receive, [Demod.h](ESP8266v1/Demod.h) processes 40,000 I/Q pairs per second. The tracking loop checks both signals every 64 pairs, or once every **1.6 ms**. Five consecutive valid checks establish lock. Once locked, the receiver can briefly rely on the lower marker if the center reference weakens. After 40 consecutive failed checks, the receiver resumes searching. It can maintain the previous correction for up to 250 ms to reduce audible interruptions.

## Reading frequency drift on the RDS display

**The receiver generates RadioText locally.** The transmitter sends the two synchronization signals. In the **HQ** profile, the receiver measures their frequency offset and sends the result to the HTML page over the serial port. The radio link carries neither a 57 kHz FM RDS subcarrier nor station messages.

> `ISB +6.513kHz -7Hz/s LOW DRIFT`

- **`+6.513kHz`** means the receiver sees the signal center 6,513 Hz above the dial frequency. A negative sign would place it below the dial frequency.
- **`-7Hz/s`** means the signed offset is decreasing by about 7 Hz per second. In this example, the signal is moving closer to the dial frequency.
- **`LOW DRIFT`** describes how fast the offset is changing. The display can show `+6.513kHz` and `STABLE` together if that offset remains nearly constant.

| Message | Meaning |
|---|---|
| `ISB SEARCHING` | The receiver is searching for both synchronization signals. |
| `ISB SYNC ACQUIRED` | The receiver has acquired or regained lock on both signals. |
| `MEASURING` | The offset is available. The receiver needs five one-second averages to estimate the drift rate. |
| `HIGH DRIFT` | The absolute drift rate exceeds 100 Hz/s. This state persists until the rate drops below 85 Hz/s in magnitude. |
| `MED DRIFT` | The initial absolute drift rate is between 20 and 100 Hz/s, inclusive. As drift slows, the receiver leaves this state below 16 Hz/s. |
| `LOW DRIFT` | Drift is low, typically below 20 Hz/s in magnitude, or the receiver is still confirming stability. |
| `STABLE` | The absolute drift rate has stayed below 3 Hz/s for 15 consecutive estimates. The receiver leaves this state at 4 Hz/s or above. |
| `ISB SYNC LOST` | The receiver has lost lock and reset the measurement history. |

The receiver adds the **signed RX Fine Tune value** to the one-second average of the residual frequency offset tracked by the loop. It then estimates the slope by fitting a straight line to the five most recent averages. The receiver applies the thresholds before rounding the displayed values. Hysteresis keeps the display from switching repeatedly between states near a threshold. At the earliest, `STABLE` appears after about **19 seconds** of continuous lock plus the display update delay. Frequency correction remains active even when the link is stable.

The reading is **relative to the oscillators in both radios**. As the boards warm up, the offset can change in either direction. The display cannot identify which board is drifting or tell you its temperature. At initial lock, the 40 kHz I/Q sample rate makes offsets that differ by multiples of 40 kHz indistinguishable. While lock holds, the software tracks crossings of the ±20 kHz boundaries. Retuning resets this tracking.

### How the HTML page receives RadioText

[LocalRadioText.h](ESP8266v1/LocalRadioText.h) and [its C5 counterpart](ESP32C5v1/src/LocalRadioText.h) reuse the 30 service bytes in each 400-byte `PCMR` audio frame. They pack 15 I/Q pairs into those bytes for the page’s RDS decoder. RadioText uses **2A** groups with PI code `0x4953`. Each cycle takes about **1.05 seconds**.

The **RDS** indicator confirms that local text is available, so it can light up during `ISB SEARCHING`. The `MONO` and `ROBUST` profiles and raw I/Q diagnostic mode disable this telemetry. RadioText reports the measurements without affecting the frequency correction loop.

## Direct I/Q transmission through the ESP8266 PBUS

Tests on the ESP8266EX revealed that the two TX DC offset compensation controls can modulate the transmitted signal. Varying each control in turn around its calibrated bias point drives two axes that are nearly in quadrature. In bench test F04, the HackRF Pro measured a phase difference of **−94.07° at 125,000 I/Q pairs/s** with the experimental test firmware. The R13 ISB firmware targets **144,000 I/Q pairs/s**.

This approach applies the I and Q components computed by the DSP directly. It avoids converting each sample to amplitude and phase to drive two tone generators in polar mode.

### Command register `0x60000594`

On the ESP8266, this address is the **indirect PBUS command port**. The firmware selects **bank 2**, then destination **0 for I** and **1 for Q**. Each I/Q pair requires two separate commands.

| Bits in `0x60000594` | Firmware use |
|---|---|
| 31–16 | Preserve the previous value. |
| 15–14 | Select bank `2`. |
| 13–5 | 9-bit data field. This signal path uses codes from 0 to 127 on each axis. |
| 4–2 | Select destination `0` or `1`. |
| 1 | Pulse the command strobe high, then low. |
| 0 | Preserve the bit’s state throughout streaming once the TX path is enabled. |

[Radio.h](ESP8266v1/Radio.h) reads the center codes `cx` and `cy` from `chip6_sleep_params[10]` and `[11]`. Each center code must be between 16 and 111, inclusive. To keep either axis from clipping, the firmware limits the maximum excursion on both axes to `min(40, cx, cy, 127 − cx, 127 − cy)`. These values depend on each chip’s calibration.

The following sequence summarizes [Bus.h](ESP8266v1/Bus.h) and [Stream.h](ESP8266v1/Stream.h). The firmware has already quantized and limited `I` and `Q`. The sign of Q accounts for the orientation of the second axis.

```text
PC   = 0x60000594
base = (read(PC) & 0xFFFF0001) | (2 << 14)
X    = base | ((cx + I) << 5)
Y    = base | ((cy - Q) << 5) | (1 << 2)

Successive writes to PC  →  X | 2,  X,  Y | 2,  Y
```

This pseudocode covers only the update of one I/Q pair. The `emit()` function prepares the radio, verifies the center codes, starts streaming, and restores the registers afterward. During setup, `pbput()` waits for bit 31 of status register `0x600005A0` to return to zero. The high-speed loop uses the CPU cycle counter to time its writes.

At 160 MHz, the firmware schedules one I/Q pair every **6.94 µs** on average. Four writes per pair add up to **576,000 register writes per second**. The CPU maintains the stream throughout transmission. This implementation drives the PBUS without TX DMA.

### Differences between the two boards

| Board | Transmit path | Default receive path |
|---|---|---|
| ESP8266 | PBUS with two 7-bit control values | [E20 raw I/Q capture](ESP8266v1/Receive.h) |
| ESP32-C5 | [TXDC register](ESP32C5v1/src/c5_iq_tx.cpp) `0x600A0C08` with two 10-bit axes | [I/Q estimator](ESP32C5v1/src/c5_isb_est.h) with automatic gain control |

The C5 also supports [raw I/Q capture via GDMA](ESP32C5v1/src/GdmaIq.h) with 4 bits for I and 4 bits for Q. This experimental mode requires GPIOs 0, 1, 3, 4, 5, 7, 10, and 23 to be free of external connections. The default profile uses the estimator.

## Troubleshooting

| Symptom | What to check |
|---|---|
| Wemos `CPU` or `MMU` build error | Set the CPU to 160 MHz and select 48 KB of IRAM. Check that [IsbPlatform.h](ESP8266v1/IsbPlatform.h) is present. |
| `The radio reported an error · ISBRX` | Receiver initialization failed. On the D1 mini, use the complete R13 folder with ESP8266 core 3.1.2. The earlier R12 release required SDK 3.0.5. If the error persists, check ROM compatibility and the memory configuration. |
| `Use ESP32-C5 Arduino 3.3.12` | Check that you selected the C5 board and the exact ESP32 board package version. |
| Serial port unavailable | Close Serial Monitor or disconnect the radio in the other tab before connecting. |
| Audio is present but no text appears | Select `HQ` and give the decoder time to receive a complete RadioText cycle. |
| `ISB SEARCHING` persists | Check the channel, reset RX Fine Tune to 0 Hz, and confirm that the other radio is transmitting in ISB mode with both synchronization signals. |

