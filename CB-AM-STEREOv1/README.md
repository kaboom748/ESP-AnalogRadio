<img width="970" height="680" alt="Capture d’écran 2026-12-20 114134" src="https://github.com/user-attachments/assets/81ff9f00-bc32-4f75-9e27-35d53caa3c36" />
# CB AM Stereo V1 · C-QUAM on ESP8266 and ESP32

Can a Wemos D1 mini send two channels of audio on one AM carrier? This project uses the ESP's radio hardware to generate and receive **C-QUAM stereo**. Each board is a half-duplex transceiver. A browser handles the microphone, playback, tuning and controls over USB serial.

**Experimental · 2.4 GHz · Tested between ESP boards.** Channel 07 is **2442.3125 MHz**. A conventional medium-wave AM stereo radio cannot tune this signal directly. Testing one would require frequency conversion and filtering. Commercial receiver compatibility and broadcast compliance remain unverified.

[Build for ESP8266](#build-for-esp8266) · [First connection](#first-connection) · [How C-QUAM works](#how-c-quam-works) · [Bench results and limitations](#bench-results-and-limitations)

<img width="970" height="680" alt="CB AM Stereo V1 browser radio with the pale fuchsia display, tuning scale and receiver controls" src="https://github.com/user-attachments/assets/81ff9f00-bc32-4f75-9e27-35d53caa3c36" />

## Build for ESP8266

The reference board is a **4 MB Wemos D1 mini running at 160 MHz**. One board handles both stereo channels. To test a link, use a second board running one of the AM sketches below.

### 1. Install the board package

1. Download the repository and extract it. Keep the entire [ESP8266_V1](ESP8266_V1/) folder together. The sketch depends on the adjacent `.h` files.
2. In Arduino IDE, open **File → Preferences**. Add `https://arduino.esp8266.com/stable/package_esp8266com_index.json` to **Additional Boards Manager URLs**.
3. Open **Boards Manager**, search for **esp8266 by ESP8266 Community** and install **3.1.2**.
4. Open [ESP8266_V1.ino](ESP8266_V1/ESP8266_V1.ino). Select **LOLIN(WEMOS) D1 R2 & mini** under **Tools → Board**.

### 2. Set the Tools menu

| Setting | Reference build |
|---|---|
| CPU Frequency | **160 MHz** |
| MMU | **16KB cache + 48KB IRAM (IRAM)** |
| Flash Size | **4MB (FS:2MB OTA:~1019KB)**. The 1 MB filesystem layout also produced the same binary. |
| lwIP Variant | v2 Lower Memory |
| Debug port / Debug Level | Disabled / None |
| Erase Flash | Only Sketch |
| Upload Speed | **115200** |
| Port | The serial port assigned to your Wemos |

The D1 mini profile supplies DIO flash mode, a 40 MHz flash clock and the bundled SDK. Leave those defaults in place.

> [!IMPORTANT]
> Two MMU options mention 48 KB of IRAM. Choose the one ending in **(IRAM)**. The option ending in **2nd Heap (shared)** is incompatible. The radio needs the extra instruction RAM for time-critical code. During raw I/Q capture, the lower 32 KB of data RAM are unavailable to the running receiver, so buffer and stack placement also matter.

### 3. Verify and upload

1. Click **Verify**. The build checks the CPU clock, MMU and SDK selection in [AmPlatform.h](ESP8266_V1/AmPlatform.h).
2. Disconnect the browser from the board and close Serial Monitor and Serial Plotter. Click **Upload**.
3. To keep a binary, choose **Sketch → Export Compiled Binary**. The reference ESP8266 build produced a 301,696-byte image. Build size can vary with the toolchain.

**115,200 baud** is the upload speed. After reset, the firmware switches to **1,500,000 baud, 8N1** for live audio. The web page selects that rate automatically. A successful upload alone does not verify that the USB-to-serial adapter can sustain live stereo audio.

## First connection

1. Open the downloaded [CB_AM_STEREO-UniversalV1.html](CB_AM_STEREO-UniversalV1.html) file in desktop Chrome or Edge. Use one tab per board.
2. Press **PORT** and select the board. Start with **CH 07**, **HQ**, **RX Fine Tune 0 Hz**, **SQ 0** and **NRSC modified 75 µs**.
3. On a suitable RF test bench, tune the second board to the same channel. Hold **PUSH TO TALK** on one radio and listen on the other. Release it to return to reception.
4. For a stereo check, use audio with distinct left and right channels. A centered voice can sound identical in mono and stereo.

With **SQ 0**, you can hear the AM envelope before stereo locks. The **STEREO** indicator requires a tracked carrier and repeated detection of the 25 Hz pilot. If the pilot fades, the receiver blends toward mono. **RX Stereo Blend** adjusts the width while locked. **ROBUST** uses a narrower receive filter. **MONO** plays the sum alone.

**APWR** is a relative attenuation control. A larger number reduces digital drive. It does not measure RF power in dBm.

### Reading the drift display

In HQ mode, the firmware reuses the page's RDS text display for **local receiver telemetry**. No RDS subcarrier or station text is transmitted.

`AM -11.270kHz -107Hz/s HIGH DRIFT`

The receiver estimates that the carrier is 11.270 kHz below the dial frequency and moving downward by 107 Hz each second. Both oscillators contribute to the reading. A radio can become **STABLE** while still several kilohertz off frequency.

The receiver estimates the slope from five one-second averages. **HIGH DRIFT** begins above 100 Hz/s and **MED DRIFT** at 20 Hz/s. **LOW DRIFT** covers slower movement. **STABLE** requires 15 consecutive slope estimates below 3 Hz/s. Tracking continues in every state. Initial acquisition repeats every 40 kHz, so a large starting error can appear displaced by a multiple of 40 kHz.

## How C-QUAM works

**C-QUAM** stands for *Compatible Quadrature Amplitude Modulation*. Its defining feature is that an ordinary AM envelope detector recovers the mono mix, even while a stereo decoder recovers two channels.

| Audio input | What the AM envelope carries | What the phase carries, apart from the pilot |
|---|---|---|
| Same signal on both channels | The full mono signal | No stereo difference |
| Left only | Half the signal | A positive difference for a positive sample |
| Right only | Half the signal | A negative difference for a positive sample |
| Equal and opposite channels | A constant envelope | The entire stereo difference |

For normalized left and right samples, let $M=(L+R)/2$ and $S=(L-R)/2$. The transmitter uses a nominal modulation factor $m=0.92$ and forms

$$
A=1+mM, \qquad B=mS+0.05\sin(2\pi\cdot25t).
$$

The complex sample sent to the I/Q path, before frequency translation and scaling, is

$$
I+jQ=A\frac{A+jB}{\sqrt{A^2+B^2}}.
$$

The normalization keeps the magnitude equal to $A$. Without it, the stereo difference would change the envelope and distort mono reception. The phase is $\theta=\arctan(B/A)$. After carrier recovery, the receiver calculates $B=A\tan\theta$, removes the pilot, undoes the scaling and reconstructs $L=M+S$ and $R=M-S$.

The **25 Hz pilot** announces stereo. The carrier provides the frequency and phase reference. A narrow 25 Hz filter in the browser protects the pilot by removing that frequency from the difference channel only. Bass shared by both channels remains in the mono mix.

### What runs where

| Stage | Implementation |
|---|---|
| Browser | Stereo PCM12 at 36 kHz for TX, modified 75 µs NRSC response, audio low-pass filtering near 10 kHz and peak protection. Direct TX files should already have the intended pre-emphasis. |
| Transmitter | Fourfold interpolation, C-QUAM correction and 144,000 direct I/Q updates per second. The CPU schedules the writes. |
| Receiver | 40,000 complex samples per second, carrier search, continuous phase and drift correction, envelope detection, pilot detection and stereo reconstruction. |

The ESP8266 writes calibrated 7-bit I/Q controls through the PBUS command register at `0x60000594`. Its E20 capture engine supplies raw receive I/Q. See [Dsp.h](ESP8266_V1/Dsp.h), [Receive.h](ESP8266_V1/Receive.h) and [Demod.h](ESP8266_V1/Demod.h). These internal radio interfaces make the firmware sensitive to changes in the Arduino core, SDK and memory layout.

## Other supported sketches

The sketches share the same browser page and C-QUAM waveform. The FM and ISB firmware families use different over-the-air formats.

| Target | Arduino sketch | Board profile and build settings | Test status |
|---|---|---|---|
| ESP32 Classic | [ESP32v1.ino](ESP32v1/ESP32v1.ino) | ESP32 Dev Module, dual core, 240 MHz, 4 MB, default partition | TX and RX tested |
| ESP32-C6 | [ESP32C6v1.ino](ESP32C6v1/ESP32C6v1.ino) | ESP32C6 Dev Module, 160 MHz, 8 MB, default 8 MB partition | TX and RX tested |
| ESP32-C5 | [ESP32C5v1.ino](ESP32C5v1/ESP32C5v1.ino) | ESP32C5 Dev Module, 240 MHz, 8 MB, default 8 MB partition | Compiled only |

Use **ESP32 by Espressif Systems 3.3.12** with DIO, 80 MHz flash and PSRAM disabled. On C5 and C6, disable **USB CDC On Boot** and use UART0 through the USB-to-serial bridge. All three ESP32 receivers default to hardware I/Q accumulation. The optional C5 GDMA path was not tested for AM.

## Bench results and limitations

The ESP8266, ESP32 Classic and ESP32-C6 exchanged stereo tones in **all six directions**. A separate HackRF Pro receiver confirmed the expected left and right phase signs. Each reading below comes from a 100 ms window in a four-second test. Higher values mean less leakage into the opposite channel.

| Transmitter → Receiver | Left, 1 kHz | Right, 3 kHz |
|---|---:|---:|
| C6 → Classic | 24.1 dB | 32.4 dB |
| C6 → ESP8266 | 21.1 dB | 26.6 dB |
| Classic → C6 | 27.8 dB | 30.8 dB |
| Classic → ESP8266 | 18.6 dB | 15.0 dB |
| ESP8266 → C6 | 30.1 dB | 26.4 dB |
| ESP8266 → Classic | 14.4 dB | 31.4 dB |

These readings varied between runs. They describe the tested boards and their placement. They do not establish full-band separation or long-term stability.

- **Pilot quality.** The digital test measured 5.0175% injection and 0.493% harmonic distortion. The RF measurements varied, especially on the ESP8266. The target of 25 ± 0.1 Hz, 5 ± 1% injection and at most 3% distortion remains unverified over the air.
- **Spectrum.** The HackRF detected images at ±144 kHz. The lower image was about −16 dBc on the C6 and Classic. Further RF filtering and calibrated measurements are needed. Treat this as experimental bench equipment.
- **Audio transport.** The radio tests used onboard tone generators and 115,200-baud diagnostics. Browser audio processing was tested offline. Sustained live music over the 1.5 Mbaud link and thermal endurance remain open tests.

## Troubleshooting the ESP8266

| Symptom | First check |
|---|---|
| Compile error mentioning CPU, MMU or SDK | Reselect the D1 mini profile, core 3.1.2, 160 MHz and the IRAM-only MMU option. |
| Missing header | Keep the `.ino` file and all its headers together in `ESP8266_V1/`. |
| Port busy or unavailable | Disconnect other tabs and close Serial Monitor and Serial Plotter. Only one application can own the port. |
| `AMRX` at startup | Check the board profile and memory layout, then reset and reconnect. The firmware checks the CPU, ROM, SDK, radio state and buffer placement before capture. |
| RX is active but STEREO stays off | Verify that both ends use AM firmware, the same channel and a stereo receive mode. Carrier acquisition and pilot detection are separate steps. |
| Audio breaks up after a successful upload | Check the USB cable and the adapter's sustained 1.5 Mbaud throughput. Upload speed only affects programming. |

## Technical references

- [ESP8266 Arduino core 3.1.2 installation](https://arduino-esp8266.readthedocs.io/en/3.1.2/installing.html) and [MMU options](https://arduino-esp8266.readthedocs.io/en/3.1.2/mmu.html)
- [47 CFR §73.128 — AM stereophonic broadcasting](https://www.law.cornell.edu/cfr/text/47/73.128), including the composite signal in paragraph (c)(8)
- [NRSC-1-C — AM pre-emphasis, de-emphasis and audio bandwidth](https://www.nrscstandards.org/standards-and-guidelines/documents/standards/nrsc-1-c-2024.pdf)
- [47 CFR §73.44 — AM transmission system emission limitations](https://www.law.cornell.edu/cfr/text/47/73.44)

