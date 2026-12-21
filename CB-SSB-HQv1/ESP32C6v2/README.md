# CB SSB Stereo · ESP32-C6 V2

**A 2.4 GHz half-duplex stereo transceiver for the ESP32-C6.** V2 adds a three-point digital attenuation curve and a way to preview the gain calculation without starting a transmission. The left and right audio channels travel in independent lower and upper sidebands.

**Tested on an 8 MB ESP32-C6.** The C6 exchanged stereo audio in both directions with the original ESP32 and the ESP8266. At APWR 63, the HackRF Pro measured a drop of about 3 dB on each tone when the firmware applied a 3 dB correction.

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

The COM29 package contains the **8 MB** images. The test board already had the matching partition table and an active `app0` slot at `0x10000`. Only the application was written. Its 798,224 bytes passed flash verification after upload and again after the radio tests. Check the actual flash size and active partition before reusing the addresses on another board. On a board with a different flash layout, use the matching build and partition map.

## First reception

1. Open the downloaded [Universal V1 HTML](../CB_SSB_STEREO-UniversalV1.html) in a desktop Web Serial browser. Use **PORT** to select the USB-to-UART bridge connected to UART0.
2. Select **channel 07, 2,442.3125 MHz** on both ISB radios. Start with **HQ**, **RX Fine Tune = 0 Hz** and **SQ = 0**. If the other board is a C5, select its 2.4 GHz band.
3. On a suitable RF test bench, use the other radio as the source. Watch for `ISB SYNC ACQUIRED` on the C6. Release **PTT** before exchanging roles.

The receiver supplies its own synchronization and drift readings to the RDS display in HQ mode. For a missing display, check the selected profile. For persistent `ISB SEARCHING`, check that both radios are using this project's ISB waveform at the same center frequency.

## Bench results · December 21, 2026

The test board on COM29 was an ESP32-C6 revision 0.0 with a 40 MHz crystal and 8 MB of flash. On the final reboot it reported `OK ISB C6 R2`, `OK TXCAL 24 0 0 0` and `reason=TX_IDLE`. The transmitter was off and the temporary correction had been cleared.

### Stereo links on channel 07

Each direction used **2,442.3125 MHz**, **HQ**, zero fine tune, APWR 63 and the default gain curve. Each transmitter sent 300 PCMT frames, or 900 ms of stereo audio, with a 1 kHz tone on the left and a 3 kHz tone on the right. The table shows how far each wanted tone stood above its leakage into the opposite channel.

| Transmitter → receiver | Left separation at 1 kHz | Right separation at 3 kHz | Accepted windows |
|---|---:|---:|---:|
| ESP32-C6 V2 → ESP32 V2 | 30.80 dB | 48.80 dB | 62 |
| ESP32 V2 → ESP32-C6 V2 | 49.55 dB | 55.30 dB | 46 |
| ESP32-C6 V2 → ESP8266 V2 | 27.40 dB | 37.50 dB | 44 |
| ESP8266 V2 → ESP32-C6 V2 | 35.60 dB | 36.90 dB | 34 |

All four links locked and completed with `u=0 f=0`. Separation was weaker at 1 kHz on both C6 transmissions. The lowest result was **27.4 dB** with the ESP8266 receiving. These readings include both radios and their gain control. They cover two frequencies on one channel.

The receiver analysis used 30 ms windows spaced 15 ms apart. A window counted only when all ten frames were locked, both wanted tones exceeded 50 PCM codes and no PCM sample reached the clipping threshold. Each entry is the median separation over the accepted windows. The ESP32-S3 was disconnected during this run.

### Check the attenuation against the RF signal

The HackRF Pro received five short C6 transmissions at fixed gain. Each carried 64 PCMT frames with both tones at a peak of 700 out of 2,047 codes. The ESP32-C6 reported RF code 22, BB code 0, zero transmit underruns, zero missed transmit deadlines and no I/Q quantizer clipping during these runs.

| APWR | Additional attenuation | Left tone (dBFS) | Right tone (dBFS) |
|---:|---|---:|---:|
| 191 | 0 dB | −55.85 | −55.97 |
| 127 | 0 dB | −47.94 | −47.90 |
| 63 | 0 dB, before | −39.89 | −39.84 |
| 63 | 3 dB | −42.88 | −42.86 |
| 63 | 0 dB, restored | −39.84 | −39.81 |

At APWR 63, `TXCAL 24 24 24 24` requested 3 dB of additional attenuation. Compared with the mean of the two surrounding 0 dB readings, the measured drop was **3.02 dB on the left and 3.04 dB on the right**. After clearing the curve, both tones returned to within 0.05 dB of their earlier readings. This checks relative attenuation. Absolute output power in dBm and range remain unmeasured.

At APWR 191, the local oscillator line measured −50.51 dBFS, above either wanted tone. Lowering digital drive reduces the wanted signal more than it reduces this leakage.

<details>
<summary>Measurement method and serial checks</summary>

The HackRF Pro used an 8 MS/s complex sample rate, a center frequency of 2,441.3125 MHz, a 3.5 MHz filter, LNA gain of 24 dB and VGA gain of 26 dB. The amplifier was off. Each reported level is the median of five central, unclipped 20 ms Hann windows with a consistent four-line pattern. The analysis integrated seven 50 Hz bins per tone and corrected for the window's 1.5-bin noise bandwidth.

The serial test verified 1,000 consecutive HQ frames, 334 ROBUST frames and 334 MONO frames. It checked all 192 APWR positions twice, once with the default curve and once with `TXCAL 24 8 4 0`. An invalid anchor of 49 was rejected without changing the existing curve.

The package includes the test records in `bench/`. COM29 identifies the C6, COM28 the original ESP32 and COM37 the ESP8266. In the C6-to-ESP8266 log, the ESP8266 reported a previous transmit frame-index fault before the test began. Its receive run and subsequent 300-frame transmit run passed. The tests used the serial protocol from Python. Browser playback and sustained operation remain untested.

</details>

## Inside the C6 signal path

The [DSP](src/Dsp.h) uses a 511-tap Hilbert transform to separate left and right sidebands. It interpolates 36 kHz stereo PCM12 to 144,000 I/Q pairs per second. The center reference and a second marker 17.5 kHz below center help the receiver identify the signal.

The [C6 transmitter](src/IqTx.cpp) updates both signed 10-bit axes with a single packed TXDC register write. It checks the selected source, the native RF setting and the local oscillator offset before starting. The C6 driver accepts a native RF argument of 0–63. The SDK adds 448 when encoding it into a 9-bit hardware field. This argument is separate from the APWR control in the HTML.

The [receiver](src/Estimator.h) uses hardware I/Q estimation with automatic gain control and a 40 kHz demodulator. The [runtime](src/arduino_runtime.cpp) masks interrupts for timed work and disables the task and interrupt watchdogs. Use a dedicated board for these experiments.

## Preview the V2 gain curve

At boot, the curve adds zero attenuation across the range. **APWR 0** gives the highest digital drive. **APWR 191** applies 23.875 dB of nominal attenuation. Each step is 0.125 dB. The C6 preserves native PHY gain and applies APWR digitally.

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

If setup fails, `TX_PHY_GAIN` indicates an unexpected native RF argument, `TX_LO` indicates an oscillator offset outside 19.5–20.5 kHz, and `TX_PRECHECK` points to a failed path check. Verify the selected board and package version before retrying. A fixed-gain receiver or calibrated instrument is needed to measure the resulting RF level.
