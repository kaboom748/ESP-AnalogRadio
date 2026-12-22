# ESP32-C6 · Dual AM HQ v1 · build 2.2

[Overview](../README.md) · [Operating guide](../OPERATION.md) · [Universal HTML](../CB_AM_DUAL-UniversalV1.html) · [Radio driver](src/NcoRadio.cpp)

**NCO2 ASK is the only live transmit path.** The radio boots idle. Both hardware oscillators reproduce the same composite signal and follow the same frequency command. The stereo information is already in the waveform before it reaches the oscillators.

| Setting | Value |
| --- | --- |
| Arduino package | Arduino-ESP32 3.3.12 |
| Build clock | 160 MHz |
| Flash layout | 8 MB |
| UART0 TX / RX | GPIO 16 / GPIO 17 |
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

The single RISC-V core shares 555 or 556 CPU cycles per RF update between the modulation pipeline, UART and radio. The C6 rounds the local oscillator request to 1 kHz after subtracting the nominal NCO offset. See [c6_sync_nco.h](src/c6_sync_nco.h).

The C6 FM driver chooses the channel calibration row, reads its native PHY gain table and selects an RF and baseband pair from the 16 C6 stages. It applies raw APWR once, using the remaining attenuation as the ASK baseline with a 12-code margin. A baseline of 127 leaves no room for AM and is rejected.

The calibrated FM ASK code sets the maximum envelope level. Both NCOs receive the same additional digital attenuation, including during the ramps.

The panel defaults to APWR 63. Lower values request more drive. APWR 0 requests the maximum. The index gives no absolute power in dBm. Use an isolated, attenuated test setup and measure the spectrum and audio separation at the intended setting. Check for receiver overload and residual spurs.

## Hardware verification on COM29

On 21 December 2026, an ESP32-C6 QFN40 revision 0.0 with 8 MB of physical flash ran build 2.2 on channel 07. The existing layout covered 4 MB. The selected app0 slot at `0x10000` had `0x140000` bytes available. Only the 796,608-byte application was written after checking the partition table and OTA selection. The [readback digest matched](../bench/results/C6/ESP32C6v1-verify-flash.txt). This preserved the installed bootloader, partition table and NVS.

**For stereo on this sample, try TX POWER 29 with RX Fine at zero.** Two 1 and 3 kHz tests at PCM12 peak 900 gave about 25 dB left and 26 dB right separation on the HackRF Pro. Relative carrier levels were about 7 to 9 dB above the two APWR 63 runs and about 4.7 dB below maximum. APWR 0 drove the expected RF and baseband registers but reduced separation to 2.4–4.2 dB. A full-scale mono test also showed strong compression. APWR 63 remains the panel default. It gave the highest separation in the full-scale stereo test.

The C6 exchanged stereo and mono with an ESP32 and an ESP8266 in both directions. No false stereo detection occurred in the four mono trials. See the [C6 measurements](../bench/C6.md) for level dependence, receiver limits and residual interference. The C5 and S3 were absent from this session.

## Build and install

From the project root on Windows, run `python build_am.py ESP32C6v1`. New builds go to `build-esp32c6`. The release [application](../firmware/ESP32C6v1/ESP32C6v1.ino.bin) and [flash offsets](../firmware/ESP32C6v1/flash_args.txt) are packaged separately.

Check the chip and layout before installing. The full image set writes the bootloader at `0x0`, the partition table at `0x8000`, the boot application data at `0xe000` and the application at `0x10000`. The full install overwrites the listed regions. Follow the [installation guide](../README.md#installation). For the packaged image, run these commands from `firmware/ESP32C6v1` in Command Prompt, replacing `PORT` with the actual UART.

```bat
esptool --chip esp32c6 --port PORT write-flash @flash_args.txt
esptool --chip esp32c6 --port PORT verify-flash 0x10000 ESP32C6v1.ino.bin
```

## Verify the firmware

With the panel disconnected, send newline-terminated commands on UART0. `STATUS` should return `OK STATUS CB_AM_DUAL 1`. `AM?` should include `build=2.2` and `tx=NCO2_ASK`. `RFPROFILE?` should return `OK RFPROFILE 1`.

After a short transmission, send `DIAG`. Inspect the `DIAG TX` line for `under=0 late=0 fault=0` and `DIAG TXSTAGE` for `applied=1 checked=1`. Check `DIAG TXSTAGE` for the channel, RF and baseband readback and DC correction row. Check `DIAG NCO` for ASK limiting and radio release. `DIAG CODES` shows the K8 through K11 counts and the ASK range. The legacy TXIQ clip field is fixed at zero on this target. Use the NCO counters to assess limiting.

The 2.2 receiver estimates the frequency slope during acquisition and updates the carrier reference in the same step as channel assignment. The universal panel reads the signed AD01 measurement. Send `DIAG` after TX to check `ask_pdm=0 ask_mode=nearest`.
