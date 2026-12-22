# ESP32-C5 · Dual AM HQ v1 · build 2.2

[Overview](../README.md) · [Operating guide](../OPERATION.md) · [Universal HTML](../CB_AM_DUAL-UniversalV1.html) · [Radio driver](src/c5_nco.cpp)

**NCO2 ASK is the only live transmit path.** The radio boots idle. Both hardware oscillators reproduce the same composite signal and follow the same frequency command. The stereo information is already in the waveform before it reaches the oscillators.

| Setting | Value |
| --- | --- |
| Arduino package | Arduino-ESP32 3.3.12 |
| Build clock | 240 MHz |
| Flash layout | 8 MB |
| UART0 TX / RX | GPIO 11 / GPIO 12 |
| Control and audio | 1,500,000 baud, 8N1 via UART bridge |
| Firmware tuning range | 2401–2482.5 MHz and 5180–5885 MHz |

## Audio and modulation

Open the universal HTML in a Web Serial browser and select the board's UART. Stereo places the left AM carrier at the dial frequency and the right one 24 kHz higher. Leave room for both. The reference is 12 kHz above the dial. TX Mono averages left and right onto a single carrier at the dial.

The transmitter interpolates 36 kHz stereo PCM to 288 kHz. The nominal modulation depth is 85% per channel, with a 5% identifier at 16 Hz on the right. HQ targets 9 kHz audio per side. HQ and ROBUST fall back to mono if the pair cannot be confirmed. MONO forces single-channel reception.

The [polar modulator](src/LivePolar.h) tracks the phase error at 288 kHz. The FM tuning grid places K9.5 at the reference, nominally 371.09375 kHz above the local oscillator. One K step is 39.0625 kHz. A single shared register write selects the same K8, K9, K10 or K11 for both NCOs. The coarse frequency bits stay fixed.

The envelope controls amplitude through ASK. Each requested attenuation is rounded to the nearest hardware code independently. The modulator never accumulates ASK error. The two amplitude registers receive matching values in separate writes. A shared frequency update alone cannot verify analog phase alignment.

## Receiver

The internal rate is 48 kcomplex/s. A 24 kHz pair gives an exact half-turn per input sample. A matched complementary FIR separates both channels. The image corrector estimates the mirror component at the tracked IF and checks its consistency before applying a bounded correction. Matched fractional delays return the stereo audio to 40 kHz for the existing PCMR link. Use firmware 2.2 at both ends.

## Power and timing

The single RISC-V core shares the timing budget between both audio channels, UART traffic and RF writes. The [C5 driver](src/c5_nco.cpp) uses distinct FM power curves for its two bands.

- **2.4 GHz** uses the calibrated RF and baseband tables to select one of 18 stages. The remaining attenuation sets the ASK baseline with a 32-code margin.
- **5 GHz** uses the first valid RF and baseband pair in the PHY table for that frequency. The [5 GHz plan](src/c5_tx_5g_plan.h) maps APWR to `32 + floor((95 × APWR + 95) / 191)`. APWR 190 and 191 reach 127 and leave no room for AM. The firmware rejects those two settings on this band.

Expect different power responses on the two bands. Keep both AM channels in the same band.

The two-carrier envelope uses the nominal FM ASK level at the peak of an unmodulated carrier pair. The modulator reserves 5.46 dB of positive excursion (5591 Q8 steps) for audio peaks. It never requests a code below zero. The reported FM code and the instantaneous ASK minimum are therefore different.

The panel defaults to APWR 63. Lower values request more drive. APWR 0 requests the maximum. The index gives no absolute power in dBm. Use an isolated, attenuated test setup and measure the spectrum and audio separation at the intended setting. Check for receiver overload and residual spurs.

## Build and install

From the project root on Windows, run `python build_am.py ESP32C5v1`. New builds go to `build-esp32c5`. The release [application](../firmware/ESP32C5v1/ESP32C5v1.ino.bin) and [flash offsets](../firmware/ESP32C5v1/flash_args.txt) are packaged separately.

Check the chip and layout before installing. The full image set writes the bootloader at `0x2000`, the partition table at `0x8000`, the boot application data at `0xe000` and the application at `0x10000`. The full install overwrites the listed regions. Follow the [installation guide](../README.md#installation). For the packaged image, run these commands from `firmware/ESP32C5v1` in Command Prompt, replacing `PORT` with the actual UART.

```bat
esptool --chip esp32c5 --port PORT write-flash @flash_args.txt
esptool --chip esp32c5 --port PORT verify-flash 0x10000 ESP32C5v1.ino.bin
```

## Verify the firmware

With the panel disconnected, send newline-terminated commands on UART0. `STATUS` should return `OK STATUS CB_AM_DUAL 1`. `AM?` should include `build=2.2` and `tx=NCO2_ASK`. `RFPROFILE?` should return `OK RFPROFILE 1`.

After a short transmission, send `DIAG`. Inspect the `DIAG TX` line for `under=0 late=0 fault=0` and `DIAG TXSTAGE` for `applied=1 checked=1`. Check `DIAG TXPOWER` for the selected band. `DIAG TXSTAGE` reports RF and baseband readback and the DC correction row. `DIAG NCO` reports the base ASK code, clamp count and whether the radio was released. `DIAG CODES` shows the four frequency counts and the ASK range.


The 2.2 receiver estimates the frequency slope during acquisition and updates the carrier reference in the same step as channel assignment. The universal panel reads the signed AD01 measurement. Send `DIAG` after TX to check `ask_pdm=0 ask_mode=nearest`.
