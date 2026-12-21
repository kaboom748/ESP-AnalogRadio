# CB SSB Stereo · ESP32-C6 V2.1

**V2.1 fixes low transmit level in direct I/Q mode.** The original build kept the C6's calibration setting of RF 22 and BB 0 on the test board, even at APWR 0. The new build uses the first RF and baseband pair from the chip's channel gain table and loads the matching DC offsets. The board selected RF 63 and BB 128. On channel 07 the two received tones rose by about **11 dB at APWR 0** and **11.2 dB at APWR 63**.

The sketch folder stays `ESP32C6v2`. The firmware identifies itself with `OK ISB C6 R2` and `build=2.1`. The universal HTML, frame format and APWR scale are unchanged. The radio still uses half-duplex independent sidebands with the left channel below center and the right channel above it.

[Arduino sketch](ESP32C6v2.ino) · [Universal control panel](../CB_SSB_STEREO-UniversalV1.html) · [Gain calculation](src/TxCorrection.h)

## Build and connect

| Setting | ESP32-C6 V2 |
|---|---|
| Arduino target | ESP32C6 Dev Module, 160 MHz |
| Board package | Arduino-ESP32 **3.3.12** |
| Flash profile | 8 MB on the tested board, DIO at 80 MHz, Arduino `default_8MB` partitions |
| USB and memory | USB CDC on boot disabled, PSRAM disabled |
| UART0 | TX on GPIO16, RX on GPIO17, 1,500,000 baud, 8N1 |
| Dial frequencies | 2,401–2,482.5 MHz |

Keep `ESP32C6v2.ino`, `build_opt.h` and the entire `src/` directory together. The C6 depends on the private PHY functions in the specified board package. Install the package and run the Windows build from the project root.

```powershell
python build_isb.py ESP32C6v2
```

The first command compiles the sketch and writes a 4 MB image and an ELF file in `build-esp32c6/`. **For the 8 MB board used here**, run the additional packaging step from the same directory.

```powershell
python package_c6_8mb.py
```

The [8 MB packaging script](../package_c6_8mb.py) uses the same ELF to create the application, bootloader and `default_8MB` partition table in `build-esp32c6-8mb/`. Neither script opens a serial port.

The COM29 package contains the **8 MB** images. The test board already had the matching partition table and an active `app0` slot at `0x10000`. Only the application was written. Its 800,592 bytes passed flash verification after upload and again after the radio tests. Check the actual flash size and active partition before reusing the addresses on another board. On a board with a different flash layout, use the matching build and partition map.

## First reception

1. Open the downloaded [Universal V1 HTML](../CB_SSB_STEREO-UniversalV1.html) in a desktop Web Serial browser. Use **PORT** to select the USB-to-UART bridge connected to UART0.
2. Select **channel 07, 2,442.3125 MHz** on both ISB radios. Start with **HQ**, **RX Fine Tune = 0 Hz** and **SQ = 0**. If the other board is a C5, select its 2.4 GHz band.
3. On a suitable RF test bench, use the other radio as the source. Watch for `ISB SYNC ACQUIRED` on the C6. Release **PTT** before exchanging roles.

The receiver supplies its own synchronization and drift readings to the RDS display in HQ mode. For a missing display, check the selected profile. For persistent `ISB SEARCHING`, check that both radios are using this project's ISB waveform at the same center frequency.

## How to check the new RF profile

**APWR 0 is maximum digital drive.** APWR 63, the panel default, applies 7.875 dB of nominal digital attenuation. RF 63 is a separate hardware setting. Both APWR positions now use the same high-gain RF and baseband pair on the test board.

After closing the browser connection, use UART0 at 1,500,000 baud, 8N1, with LF line endings. Send `STOP` before issuing commands. These controls do not start a transmission.

| Command | Effect |
|---|---|
| `RFPROFILE?` | Read the selected profile. The default is 1. |
| `RFPROFILE 0` | Use the previous calibration-mode RF and baseband settings for comparison. |
| `RFPROFILE 1` | Restore the channel table profile. Reset also selects this profile. |
| `RFTABLE?` | Preview the first RF and BB pair for channels 1–13. The Wi-Fi digital trim is shown for reference. The direct I/Q DSP uses its own APWR and TXCAL multipliers. |
| `DIAG` | Read the last stream's settings and hardware checks. |

The [radio driver](src/IqTx.cpp) selects the nearest channel from 1 to 13, within 2.5 MHz of its center. For dial frequencies outside that coverage, it retains the original calibration profile. An unsupported table entry or a failed readback stops the stream. The board returned a valid pair for all 13 channels. **RF measurements cover only channel 07.**

On this C6, a successful transmission produced the following status.

```text
OK DIAG TXSTAGE profile=1 applied=1 ch=7 native=22 rf=63 bb=128 dc=1 rf_word=511 bb_word=128 checked=1
```

The driver verifies the two gain registers and all four DC offset words before streaming. `rf_word=511` is the hardware encoding of 448 + 63. `dc=1` selects the row used for BB 128. `profile` is the current selection, while `applied` and `checked` describe the last attempt. Both are zero immediately after boot. The [DSP](src/Dsp.h) scales both axes together if a transient would exceed the available headroom. `DRIVE limited` counts these events and `peak_code` reports the largest absolute I/Q code.

## Bench results · December 21, 2026

The test board on COM29 was an ESP32-C6 revision 0.0 with a 40 MHz crystal and 8 MB of flash. The final reboot confirmed `build=2.1`, `RFPROFILE 1`, `TXCAL 24 0 0 0` and `reason=TX_IDLE`.

### Measured change at the two power settings

The HackRF Pro measured a 1 kHz left tone and a 3 kHz right tone on channel 07. Each burst contained 64 frames, or 192 ms of audio, at a peak of 700 out of 2,047 codes per channel. The comparison used the same board, antenna position, input samples and receiver gain. For each APWR setting the test switched from profile 0 to profile 1 and back to profile 0. The baseline is the mean of the two surrounding profile 0 readings in dBFS.

| APWR | Tone | Profile 0 (dBFS) | Profile 1 (dBFS) | Increase |
|---:|---|---:|---:|---:|
| 0 | Left | −32.175 | −21.19 | +10.99 dB |
| 0 | Right | −32.100 | −21.19 | +10.91 dB |
| 63 | Left | −39.895 | −28.72 | +11.18 dB |
| 63 | Right | −39.870 | −28.69 | +11.18 dB |

The digital multiplier and peak I/Q code stayed the same across the two profiles. At APWR 0 they were 42,560 in Q20 and 103 codes. At APWR 63 they were 17,189 and 42 codes. Neither the limiter nor the quantizer clipped these signals. The original V2 image also measured −32.20 / −32.19 dBFS at APWR 0 and −40.00 / −39.95 dBFS at APWR 63 before the update.

These are **relative received levels**. The extra decimal places show the arithmetic used for the comparison. Absolute output power in dBm, range and continuous operation have not been measured. The local oscillator leakage also increased. At APWR 191 it measured −41.98 dBFS, above both wanted tones at about −44.6 dBFS.

### Stereo link checks

| Transmitter → receiver | APWR | Left separation at 1 kHz | Right separation at 3 kHz |
|---|---:|---:|---:|
| C6 → ESP32 | 0 | 31.2 dB | 51.3 dB |
| C6 → ESP8266 | 0 | 29.0 dB | 47.1 dB |
| C6 → ESP32 | 63 | 31.7 dB | 48.4 dB |
| C6 → ESP8266 | 63 | 27.45 dB | 45.9 dB |
| ESP32 → C6 | 63 | 50.7 dB | 55.1 dB |
| ESP8266 → C6 | 63 | 33.4 dB | 37.4 dB |

All six links locked and completed with `u=0 f=0`. The C6 maintained 144,000 I/Q pairs per second without a reported missed TX deadline. Separation remained weaker on the left for both receivers. The ESP32-S3 was disconnected.

<details>
<summary>Measurement settings and verification</summary>

The HackRF Pro sampled at 8 MS/s, centered on 2,441.3125 MHz with a 3.5 MHz baseband filter, LNA gain 24 dB, VGA gain 26 dB and the amplifier off. The analysis used five central 20 ms Hann windows, seven bins per tone and a 1.5-bin noise bandwidth correction. A separate 3 dB TXCAL command at APWR 63 reduced both tones by about 2.9 dB.

The peer tests used HQ and zero fine tune, with 160 frames at APWR 0 and 300 frames at APWR 63. Each separation value is the median of overlapping, synchronized and unclipped 30 ms windows in the decoded audio. The serial checks covered 1,000 HQ frames, 334 ROBUST frames, 334 MONO frames, and all 192 APWR values for each of two calibration curves. Python exercised the panel protocol. Browser playback was outside the test.

The `bench/` folder contains the logs. `initial-*` comes from the previous V2 binary, `original-*` from profile 0 and `corrected-*` from profile 1. The peer files use COM29 for the C6, COM28 for the ESP32 and COM37 for the ESP8266. The firmware leaves the transmitter idle at boot.

</details>

## Inside the C6 signal path

The [DSP](src/Dsp.h) uses a 511-tap Hilbert transform to separate left and right sidebands. It interpolates 36 kHz stereo PCM12 to 144,000 I/Q pairs per second. The center reference and a second marker 17.5 kHz below center help the receiver identify the signal.

The [C6 transmitter](src/IqTx.cpp) updates both signed 10-bit axes with a single packed TXDC register write. It checks the selected source, the native RF setting and the local oscillator offset before starting. The C6 driver accepts a native RF argument of 0–63. The SDK adds 448 when encoding it into a 9-bit hardware field. This argument is separate from the APWR control in the HTML.

The [receiver](src/Estimator.h) uses hardware I/Q estimation with automatic gain control and a 40 kHz demodulator. The [runtime](src/arduino_runtime.cpp) masks interrupts for timed work and disables the task and interrupt watchdogs. Use a dedicated board for these experiments.

## Preview the V2 gain curve

At boot, the curve adds zero attenuation across the range. **APWR 0** gives the highest digital drive. **APWR 191** applies 23.875 dB of nominal attenuation. Each step is 0.125 dB. The C6 applies APWR digitally after selecting the RF profile.

Disconnect the browser before opening a serial terminal at 1.5 Mbaud with LF line endings. The following example changes a temporary setting, inspects it and restores the default without transmitting.

```text
STOP
ISB?
CAPABILITIES?
TXCAL?
TXCAL 24 8 4 0
TXPLAN 24 96
TXCAL 24 0 0 0
TXPLAN 24 96
```

| Reply or field | Interpretation |
|---|---|
| `OK ISB C6 R2` | The expected C6 firmware is running. |
| `OK CAPABILITIES RX=2.4 TX=2.4` | The only valid calibration band selector is `24`. |
| `OK TXCAL 24 8 4 0` | Add 1 dB at APWR 0, 0.5 dB at 96 and 0 dB at 191. |
| `trim256=128` | The first preview at APWR 96 includes the extra 0.5 dB. |
| `trim256=0` | The second preview confirms that the curve is clear. |

Each anchor accepts 0–48 eighths of a dB, for up to 6 dB of extra attenuation. The firmware interpolates between anchors and checks all 192 APWR positions before accepting the curve. A rejected curve leaves the previous one in place. Resetting the board clears all adjustments.

## Read the last transmission

Send `STOP` and `DIAG` after the stream ends. In `TXPOWER`, expect `coarse8=0` and `digital8` equal to the requested APWR. `trim256` is the extra attenuation in 1/256 dB. `keyed=1` records that the driver permitted the last stream to start. In `TXIQ`, `peak` measures timing delay in cycles and `clip` counts digital clipping.

If setup fails, `TX_TABLE` indicates an unsupported channel gain pair and `TX_READBACK` indicates a mismatch in the RF, BB or DC registers. `TX_PHY_GAIN` indicates an unexpected native RF argument, `TX_LO` indicates an oscillator offset outside 19.5–20.5 kHz, and `TX_PRECHECK` points to a failed path check. Verify the selected board and package version before retrying. A fixed-gain receiver or calibrated instrument is needed to measure the resulting RF level.
