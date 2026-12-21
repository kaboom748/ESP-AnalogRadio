# CB SSB Stereo · ESP32-C5 V2.1

**V2.1 corrects low transmit gain in direct I/Q mode on both bands.** On the tested C5, the received tones rose by **7.5–7.9 dB on channel 07** and **4.7 dB at 5,745 MHz**. Select **APWR 0** for the highest digital drive. The universal panel still starts at **63**. No HTML or wire protocol change is required.

The ESP32-C5 has one RF chain and operates half-duplex on one band at a time. Select 2.4 GHz to communicate with the ESP32, ESP32-S3, ESP32-C6 or ESP8266 versions. The sketch folder remains `ESP32C5v2`. Send `ISB?` to check for `OK ISB C5 R2` and `build=2.1` on the same line.

[Arduino sketch](ESP32C5v2.ino) · [Universal control panel](../CB_SSB_STEREO-UniversalV1.html) · [Band selection](src/c5_bands.h)

## Build and connect

| Setting | ESP32-C5 V2.1 |
|---|---|
| Arduino target | ESP32C5 Dev Module, 240 MHz |
| Board package | Arduino-ESP32 **3.3.12** |
| Flash profile | 8 MB, DIO at 80 MHz, Arduino `default` partition table |
| USB and memory | USB CDC on boot disabled, PSRAM disabled |
| UART0 | TX on GPIO11, RX on GPIO12, 1,500,000 baud, 8N1 |
| Accepted dial frequencies | 2,401–2,482.5 MHz and 5,180–5,885 MHz |

Keep `build_opt.h` and the whole `src/` directory with the sketch. The radio code depends on private PHY functions in this board package. Install the package, then run the Windows build from the project root.

```powershell
python build_isb.py ESP32C5v2
```

The script creates `build-esp32c5/ESP32C5v2.ino.bin` without flashing. Close the Web Serial page before uploading. The [flash map](../firmware/ESP32C5v2/flash_args.txt) in the release archive matches the tested 8 MB module with the Arduino `default` partition layout. Verify the partition table and active slot before flashing another board. **The C5 bootloader starts at `0x2000`.** The application starts at `0x10000`.

## First reception

1. Connect to the board's USB-to-UART bridge. Open a local copy of [Universal V1](../CB_SSB_STEREO-UniversalV1.html) in a desktop Web Serial browser and select **PORT**.
2. Begin on **channel 07, 2,442.3125 MHz**, with **HQ**, **RX Fine Tune = 0 Hz** and **SQ = 0**. Use another radio running this project's ISB firmware as the source on a suitable test bench.
3. Watch for `ISB SYNC ACQUIRED`. The HQ receiver generates the RDS text locally. A green RX light alone only indicates an open audio path.
4. For a 5 GHz test, use a second radio that supports the same ISB waveform on that band. The panel includes a **5,745 MHz** preset. Confirm the requested frequency in the `OK RX` response when using a serial host.

The accepted ranges describe firmware input limits. The two RF test frequencies do not establish performance over either entire band.

## Radio paths

The [transmit DSP](src/Dsp.h) uses a 511-tap Hilbert filter to place left audio below center and right audio above it. It interpolates 36 kHz PCM12 by four, adds the center reference and a marker at −17.5 kHz, and compensates for the local oscillator offset.

The [C5 driver](src/c5_iq_tx.cpp) packs signed 10-bit I and Q into one TXDC write at 144,000 pairs per second. Both DAC branch scale settings remain at 1. The driver checks the selected path before enabling a stream. The [default receiver](src/c5_isb_est.h) uses an I/Q estimator and automatic gain control to feed the 40 kHz demodulator.

> **Optional raw capture** — The experimental [GDMA path](src/GdmaIq.h) requires fixed gain and uses GPIOs 0, 1, 3, 4, 5, 7, 10 and 23 for four I bits and four Q bits. Leave those pins free of external connections before selecting it. Normal operation uses the estimator. Reset the board or send `PATH 0 -1 3 1` while idle to restore the default receive path.

## Transmit power

The earlier build used the fixed RF and baseband (BB) settings from the C5 calibration routine. V2.1 selects the first analog gain pair from the C5 PHY table for the active band and rounded dial frequency in MHz. It loads the DC offsets for that band and BB index, then verifies the RF, BB and four offset words before it streams audio. A mismatch stops the stream. The two oscillator tone generators stay off in direct I/Q mode.

| Dial frequency | Original RF / BB | Selected RF / BB | DC index | RF / BB register readback |
|---|---:|---:|---:|---:|
| Channel 07 · 2,442.3125 MHz | 39 / 1 | 63 / 3 | 2 | 511 / 396 |
| 5 GHz preset · 5,745 MHz | 473 / 1 | 491 / 1 | 1 | 491 / 4 |

These values came from the tested board. The driver preserves all nine RF bits at 5 GHz. For example, the table preview returned RF 511 at 5,180 MHz and RF 491 at 5,745 MHz. Forcing 511 across the band would discard the frequency calibration. The Wi-Fi digital trim appears in the preview for reference. The ISB DSP applies APWR and the user curve once and limits excessive peaks on both axes together.

Close the browser connection, open UART0 at 1,500,000 baud with LF line endings and send `STOP` before using these commands.

| Command | Function |
|---|---|
| `RFPROFILE?` | Read the current selection. Reset selects 1. |
| `RFPROFILE 0` | Temporarily use the original C5 calibration routine for comparison. |
| `RFPROFILE 1` | Restore the frequency-dependent gain pair. |
| `RFTABLE?` | Inspect the current dial's gain pair on the active band without keying the transmitter. At boot the preview uses channel 07. |
| `DIAG` | Read the previous transmission's gain settings and checks. |

In `TXSTAGE`, `profile` is the current selection. After a successful transmission with the default profile, expect `applied=1` and `checked=1`. Both are zero before the first transmission. In `DRIVE`, `limited` counts limited I/Q pairs and `peak_code` reports the highest absolute I/Q code. A `TX_TABLE`, `TX_DC_CAL` or `TX_READBACK` error points to an invalid table entry, missing calibration or a failed register check. Check the board target and pinned SDK version.

## Bench results · December 21, 2026

The test board on COM36 was an ESP32-C5 revision 1.0 with an automatically detected 48 MHz crystal and 8 MB of flash. The partition table matched the build and app0 was active. Only the application at `0x10000` was written. The 865,376-byte image passed flash verification again after the tests. On reboot, the radio reported `build=2.1`, `TX_IDLE`, profile 1 and zero extra attenuation on both bands.

### Relative RF level

| Dial | APWR | Original profile (dBFS) | New profile (dBFS) | Gain |
|---|---:|---:|---:|---:|
| 2,442.3125 MHz | 0 | −22.56 | −15.03 | +7.53 dB |
| 2,442.3125 MHz | 63 | −31.46 | −23.61 | +7.85 dB |
| 5,745 MHz | 0 | −36.90 | −32.24 | +4.66 dB |
| 5,745 MHz | 63 | −44.75 | −40.02 | +4.74 dB |

Each row averages the left and right tone levels in dBFS. The comparison used profile 0, then profile 1, then profile 0 at the same dial and APWR. The original column averages the two surrounding profile 0 readings. The independent V2 image gave the same baseline to within 0.1 dB per tone. Gains use the unrounded averages.

The HackRF Pro used 8 MS/s, a 3.5 MHz filter, LNA 16 dB, VGA 18 dB, amplifier off and a center frequency 1 MHz below the dial. Each burst contained 64 frames of a 1 kHz left tone and a 3 kHz right tone at 700 peak PCM12 codes per channel. Measurements used the median of five central 20 ms Hann windows with seven FFT bins per tone. There were no clipped samples in those windows. The C5 reported no digital clipping, limiting, underruns or late TX samples in these comparisons. A separate 3 dB trim reduced the measured tones by about 3.4 dB at 2.4 GHz and 3.0 dB at 5 GHz.

These are **relative received levels**. The results do not establish absolute power in dBm, range, spectral compliance or continuous-duty performance. Compare profiles within a row. The propagation path and receiver response vary between bands. The local oscillator leakage at 5,745 MHz also rose by about 5 dB.

### Stereo links on channel 07

| Transmitter → receiver | APWR | Frames sent | Left separation | Right separation |
|---|---:|---:|---:|---:|
| C5 → ESP32 | 0 | 160 | 28.8 dB | 39.45 dB |
| C5 → ESP8266 | 0 | 160 | 18.6 dB | 15.4 dB |
| C5 → ESP32 | 63 | 300 | 29.4 dB | 35.5 dB |
| C5 → ESP8266 | 63 | 300 | 31.1 dB | 24.1 dB |
| ESP32 → C5 | 63 | 300 | 47.6 dB | 52.6 dB |
| ESP8266 → C5 | 63 | 300 | 36.3 dB | 34.65 dB |

Each figure is the median across synchronized, unclipped 30 ms windows in HQ mode with zero fine tune. Both receivers locked at APWR 0 and 63. On this bench the nearby ESP8266 gave better separation at APWR 63. A second 160-frame test at APWR 0 measured 14.9 / 20.1 dB, compared with 26.85 / 22.4 dB at 63 over the same duration. One initial ESP8266-to-C5 run lost serial synchronization on the ESP8266 (`fault=6`). The 300-frame retry and a separate 160-frame run both passed.

At 5 GHz, the HackRF confirmed the two transmitted sidebands. A second 5 GHz ISB radio was unavailable for a decoded stereo link test. The serial tests checked HQ, ROBUST and MONO reception on both bands, 3,336 PCMR frames in total, and all 192 APWR settings for two curves on each band. A Python host exercised the universal panel's serial protocol. Browser audio playback was outside the test.

The release archive includes the raw logs in `bench/`. Files named `baseline-*` use the original V2 image. Files named `old-*` and `new-*` use V2.1 profiles 0 and 1. The peer logs identify the C5 as COM36, the ESP32 as COM28 and the ESP8266 as COM37.

## Try a calibration curve without transmitting

With the radio idle, send these commands one at a time.

```text
STOP
ISB?
CAPABILITIES?
TXCAL?
TXCAL 24 8 4 0
TXPLAN 24 96
TXPLAN 5 96
TXCAL 24 0 0 0
```

- `ISB?` identifies the firmware as `OK ISB C5 R2`. `TXCAL?` prints one curve for band `24` and one for band `5`.
- APWR runs from 0 to 191. Each step adds a nominal 0.125 dB of digital attenuation. The three calibration values add **extra attenuation** at APWR 0, 96 and 191. Each accepts 0–48 eighths of a dB.
- The example adds 1 dB, 0.5 dB and 0 dB at those points on 2.4 GHz. Expect `trim256=128` at APWR 96. The 5 GHz setting stays independent and reads `trim256=0` after a fresh boot.
- The last command clears the 2.4 GHz curve. Resetting the board clears both curves. The [curve validator](src/TxCorrection.h) checks all 192 APWR positions before replacing a curve. An invalid command leaves the previous curve in place.

## Diagnostics

After a stream, send `STOP` and `DIAG`. In `TXPOWER`, `band` identifies the selected curve, `digital8` gives the APWR contribution, and `trim256` gives additional attenuation in 1/256 dB. Divide `gainq20` by 1,048,576 to obtain the nominal multiplier. `keyed=1` means the driver authorized the last stream. These fields cannot establish radiated power in dBm.

In `TXIQ`, `peak` measures lateness in CPU cycles and `clip` counts digital clipping. For tuning problems, check `CAPABILITIES?` and the actual `OK RX` frequency. The C5's `ISB?` line always prints `fine=0`. The [runtime](src/arduino_runtime.cpp) disables task and interrupt watchdogs and masks interrupts for timed radio work. Keep unrelated services off during testing.
