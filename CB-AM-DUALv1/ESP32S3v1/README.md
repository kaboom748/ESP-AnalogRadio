# ESP32-S3 · Dual AM HQ v1 · build 2.2

[Overview](../README.md) · [Operating guide](../OPERATION.md) · [Universal HTML](../CB_AM_DUAL-UniversalV1.html) · [Radio driver](src/e32_tx_radio.cpp)

**NCO2 ASK is the only live transmit path.** The radio boots idle. Both hardware oscillators reproduce the same composite signal and follow the same frequency command. The stereo information is already in the waveform before it reaches the oscillators.

| Setting | Value |
| --- | --- |
| Arduino package | Arduino-ESP32 3.3.12 |
| Build clock | 240 MHz |
| Build flash size | 16 MB |
| UART0 TX / RX | GPIO 43 / GPIO 44 |
| Control and audio | 1,500,000 baud, 8N1 via UART bridge |
| Firmware tuning range | 2401–2482.5 MHz |

## Audio and modulation

Open the universal HTML in a Web Serial browser and select the board's UART. Stereo places the left AM carrier at the dial frequency and the right one 24 kHz higher. Leave room for both. The reference is 12 kHz above the dial. TX Mono averages left and right onto a single carrier at the dial.

The transmitter interpolates 36 kHz stereo PCM to 288 kHz. The nominal modulation depth is 85% per channel, with a 5% identifier at 16 Hz on the right. HQ targets 9 kHz audio per side. HQ and ROBUST fall back to mono if the pair cannot be confirmed. MONO forces single-channel reception.

The [polar modulator](src/LivePolar.h) tracks the phase error at 288 kHz. The FM tuning grid places K9.5 at the reference, nominally 371.09375 kHz above the local oscillator. One K step is 39.0625 kHz. A single shared register write selects the same K8, K9, K10 or K11 for both NCOs. The coarse frequency bits stay fixed.

The envelope controls amplitude through ASK. Each requested attenuation is rounded to the nearest hardware code independently. The modulator never accumulates ASK error. The two amplitude registers receive matching values in separate writes. A shared frequency update alone cannot verify analog phase alignment.

## Receiver

The internal rate is 48 kcomplex/s. A 24 kHz pair gives an exact half-turn per input sample. A matched complementary FIR separates both channels. The image corrector estimates the mirror component at the tracked IF and checks its consistency before applying a bounded correction. Matched fractional delays return the stereo audio to 40 kHz for the existing PCMR link. Use firmware 2.2 at both ends.

## Power and timing

The two LX7 cores share a queue. One core prepares the stereo signal with PIE vector instructions and the other schedules RF updates. The ULP monitors timing summaries. The firmware runs a SIMD check before enabling the radio. See [service.cpp](src/service.cpp).

The S3 FM driver takes the RF and baseband settings from the S3 PHY. Its provisional power curve uses a base attenuation of `28 + floor((99 × APWR + 95) / 191)`. At APWR 191 this reaches 127 and leaves no room for AM. The firmware refuses that setting. Near the upper end, the remaining envelope range is small.

The two-carrier envelope uses the nominal FM ASK level at the peak of an unmodulated carrier pair. The modulator reserves 5.46 dB of positive excursion (5591 Q8 steps) for audio peaks. It never requests a code below zero. The reported FM code and the instantaneous ASK minimum are therefore different.

The panel defaults to APWR 63. Lower values request more drive. APWR 0 requests the maximum. The index gives no absolute power in dBm. Use an isolated, attenuated test setup and measure the spectrum and audio separation at the intended setting. Check for receiver overload and residual spurs.

## Hardware verification on COM27

On 21 December 2026, build 2.2 was installed on an ESP32-S3 QFN56 revision 0.2 with a 40 MHz crystal, 16 MB of physical flash and 8 MB of embedded PSRAM. The existing partition table and OTA selection matched the release. Only the 736,448-byte application was written into app0 at `0x10000`. Its [readback digest matched](../bench/results/S3/ESP32S3v1-verify-flash.txt). The bootloader, partition table, NVS and second application slot were preserved. The packaged partition map uses the first 4 MB. Physical capacity alone does not expand those partitions.

**Keep TX POWER 63 as a starting point with the ESP32 receiver.** APWR 80 gave higher full-scale separation on the HackRF but the ESP32 intermittently returned to mono. The 23-setting sweep on channel 07 used a 1 kHz left tone and a 3 kHz right tone at PCM12 peak 900. At 80 the weaker side measured 24.4 dB of separation, compared with 20.8 dB at 63. Received carrier levels fell by about 1.9 dB. The universal panel still starts at 63 and 0 remains the maximum drive request. At 0 the two tones leaked heavily between channels even though the spacing was correct.

The [boot log](../bench/results/S3/boot.txt) confirms two cores, SIMD and ULP self-tests, no RF writes and rejection of legacy TX controls. The [full-scale run](../bench/results/S3/full-1.txt) recorded 1,097,280 paired updates, 2,194,560 ASK writes, zero TX underruns and zero missed ULP blocks. These timing checks cannot guarantee analog linearity.

See the [S3 measurements](../bench/S3.md) for the mono envelope test, stereo separation at two audio levels, receiver tuning, carrier drift and serial interruptions. The [interactive report in French](../bench/Mesures-S3-2.2.html) operates offline without controlling a board.

## Build and install

From the project root on Windows, run `python build_am.py ESP32S3v1`. New builds go to `build-esp32s3`. The release [application](../firmware/ESP32S3v1/ESP32S3v1.ino.bin) and [flash offsets](../firmware/ESP32S3v1/flash_args.txt) are packaged separately.

Check the chip and layout before installing. The full image set writes the bootloader at `0x0`, the partition table at `0x8000`, the boot application data at `0xe000` and the application at `0x10000`. The full install overwrites the listed regions. Follow the [installation guide](../README.md#installation). For the packaged image, run these commands from `firmware/ESP32S3v1` in Command Prompt, replacing `PORT` with the actual UART.

```bat
esptool --chip esp32s3 --port PORT write-flash @flash_args.txt
esptool --chip esp32s3 --port PORT verify-flash 0x10000 ESP32S3v1.ino.bin
```

## Verify the firmware

With the panel disconnected, send newline-terminated commands on UART0. `STATUS` should return `OK STATUS CB_AM_DUAL 1`. `AM?` should include `build=2.2` and `tx=NCO2_ASK`. `RFPROFILE?` should return `OK RFPROFILE 1`.

After a short transmission, send `DIAG`. Inspect the `DIAG TX` line for `under=0 late=0 fault=0` and `DIAG TXSTAGE` for `applied=1 checked=1`. Check `DIAG S3` for `simd=1`, two cores, ULP self-test status and missed blocks. Check `DIAG NCOSTATS` for the ASK range and `DIAG NCO` for limiting and register restoration. An `ERR SIMD` at startup means the vector self-test failed.

The 2.2 receiver estimates the frequency slope during acquisition and updates the carrier reference in the same step as channel assignment. The universal panel reads the signed AD01 measurement. Send `DIAG` after TX to check `ask_pdm=0 ask_mode=nearest`.
