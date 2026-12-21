# CB SSB Stereo · ESP32-S3 V1

**Dual-core direct I/Q transmission with 128-bit vector filtering on transmit and receive.** This firmware turns an ESP32-S3 into a half-duplex 2.4 GHz stereo radio. It carries the left channel in the lower sideband and the right channel in the upper sideband, with a shared phase reference.

The S3 exchanged audio in both directions with an [original ESP32 running V2](../ESP32v2/README.md). On channel 07, correcting the S3's I/Q imbalance improved the weaker of the two measured separation values from **27.8 to 49.4 dB**.

[Arduino sketch](ESP32S3v1.ino) · [Universal control panel](../CB_SSB_STEREO-UniversalV1.html) · [Vector kernel](src/S3Hilbert.h)

## Build and connect

| Setting | ESP32-S3 V1 |
|---|---|
| Arduino target | ESP32S3 Dev Module, dual-core Xtensa LX7 |
| Board package | Arduino-ESP32 **3.3.12** with ESP-IDF 5.5.5 |
| CPU and flash | Fixed 240 MHz, 16 MB flash on the test board, DIO at 80 MHz |
| Partitions and memory | Arduino `default`, PSRAM disabled |
| Serial link | UART0, TX on GPIO43, RX on GPIO44, 1,500,000 baud, 8N1 |
| USB CDC on boot | Disabled. Use the USB-to-UART bridge connector. |
| Tuning range | 2,401–2,482.5 MHz |

Keep `ESP32S3v1.ino`, `build_opt.h` and all of `src/` in the sketch folder. The radio depends on private PHY routines in the specified board package. With that package installed on Windows, run the following from the project root.

```powershell
python build_isb.py ESP32S3v1
```

The script writes `build-esp32s3/ESP32S3v1.ino.bin` without flashing the board. In the Arduino IDE, use the settings above and close the Web Serial connection before uploading. For the packaged images, use the ESP32S3v1 flash map. The S3 bootloader starts at `0x0` and the application starts at `0x10000`.

## First link

1. Open a local copy of [Universal V1](../CB_SSB_STEREO-UniversalV1.html) in a desktop browser with Web Serial support. Use one tab per radio. Choose **PORT** and select the S3's UART bridge. On boards with two USB connectors, the native USB port is separate.
2. Tune both ISB radios to **channel 07, 2,442.3125 MHz**. Start with **HQ**, **RX Fine Tune = 0 Hz**, **SQ = 0** and **APWR 63**.
3. On an RF test bench, hold **PTT** on one radio and watch for `ISB SYNC ACQUIRED` on the other. Release **PTT** to listen again. Repeat with the radios reversed.

The HQ receiver generates the RDS display locally from synchronization and frequency drift measurements. An illuminated RDS indicator alone does not confirm lock.

## Where the work runs

| Resource | Job |
|---|---|
| [Core 0 during TX](src/e32_pcm_worker.cpp) | Reads UART audio, manages frame credits, runs the Hilbert filter and interpolator, and prepares four I/Q pairs per stereo input sample. |
| [Internal DRAM](src/service.cpp) | Holds 128 blocks of four pairs. The I/Q payload occupies 4 KiB, enough for about 3.56 ms at full capacity. |
| [Core 1 during TX](src/IqTx.cpp) | Uses the cycle counter to schedule 144,000 pairs/s. It writes I and Q sequentially through the two calibrated 9-bit PBUS TXDC controls. |
| [Core 1 during RX](src/Estimator.h) | Reads the hardware estimator at 40,000 pairs/s, adjusts gain and demodulates both channels. Core 0 is parked during the timed RX loop. |
| [ULP-FSM](src/s3_ulp.cpp) | Accumulates timing summaries after each stream. The main CPUs perform the sample processing and RF writes. |

The [511-tap Hilbert filter](src/S3Hilbert.h) uses Xtensa PIE assembly. Each 128-bit load brings in eight signed 16-bit values. The kernel uses `ee.vmulas.s16.accx` and reads the signed 40-bit accumulator. At startup the firmware checks 1,536 samples against a scalar reference, including impulse, full-scale and pseudorandom inputs. A mismatch stops initialization with `ERR SIMD`.

The [transmit DSP](src/Dsp.h) converts 36 kHz stereo PCM12 into a complex signal, interpolates by four and adds a center reference and a marker at −17.5 kHz. The local oscillator sits about 20 kHz below the requested center. The DSP compensates for synthesizer rounding before quantizing the two axes.

## Channel 07 gain and image correction

APWR ranges from **0** for the highest drive to **191** for the lowest. Each step adds a nominal 0.125 dB of attenuation. The driver searches the S3 PHY's 18-entry gain table, keeps the calibrated baseband setting and chooses an RF level at or below the native one. The DSP applies the balance of the attenuation.

Two additional corrections apply only at **2,442,312,500 Hz**, in **bank 1**, with **hybrid mode enabled**.

- `DRIVE8 24` adds 3 dB of digital drive. A common limiter scales both axes together and leaves two codes of headroom.
- `IQBAL 4 568` compensates for a measured image on the test S3. For a complex sample `z`, the corrected sample is `z + ((4 + 568j) / 16384) × conjugate(z)`. The coefficients are specific to the board and can be changed without rebuilding.

Disconnect the browser, open a terminal at 1.5 Mbaud and send `STOP` first. End each command with LF. Changes last until reset.

| Command | What to check |
|---|---|
| `ISB?` | Look for `OK ISB ESP32S3 R1` with `simd=1 cores=2`. |
| `IQBAL 0 0` / `IQBAL 4 568` | Disable or restore image compensation. Each signed coefficient accepts −1,024 through 1,024. |
| `DRIVE8 0` / `DRIVE8 24` | Disable or restore the supplement independently of image compensation. |
| `HYBRID 0` / `HYBRID 1` | Use native RF gain with all-digital attenuation, or restore hybrid mode. Mode 0 disables both corrections. |
| `BANK 1` / `BANK 2` | Choose the TXDC pair. Bank 2 disables both channel-specific corrections. |
| `IQPROBE 63` | Check the TXDC axes on channel 07 with transmit clocks off. |
| `DIAG` | Inspect `IQBAL appliedReal` and `appliedImag`, `DRIVE applied8` and `limited`, and the `S3` timing counters. |

Immediately after a reset, the applied values are zero until a stream runs. A boot report of `simd=1 cores=2 ulp=1` confirms the vector and ULP startup checks. `TXIQ peak` measures delay in cycles. `TXPOWER peak_code` measures digital excursion.

## What changed on the bench

At APWR 63, the HackRF Pro measured the left tone at −30.58 dBFS with digital attenuation alone and −28.48 dBFS with the final profile. The right tone moved from −30.56 to −28.45 dBFS. The improvement was **about 2.1 dB**. These are relative receiver readings under fixed gain.

| S3 transmitting to ESP32 | 1 kHz left separation | 3 kHz right separation |
|---|---:|---:|
| Before I/Q correction | 27.8 dB | 54.9 dB |
| Final firmware | **50.5 dB** | **49.4 dB** |

The correction traded some separation at 3 kHz for a larger improvement at 1 kHz. The image of the center reference measured −50.39 dBc after reboot. Repeat the comparison on your own hardware before adopting the coefficients. Absolute output power, full-band performance and continuous operation remain unverified.

## Check a board without transmitting

With `pyserial` installed and the browser disconnected, substitute your UART port for `COM27`. The dry test runs the DSP and timing loop in RAM.

```powershell
python test_isb.py --port COM27 info
python test_isb.py --port COM27 probe --apwr 191
python test_isb.py --port COM27 rx --frames 1000 --profile HQ
python test_isb.py --port COM27 dry --frames 333 --apwr 63
```

If the board reports `ERR SIMD` or `ERR PHY`, verify the target, clock and exact board package. The [runtime](src/arduino_runtime.cpp) disables task and interrupt watchdogs and masks interrupts for timed work. Keep Wi-Fi, Bluetooth and competing USB services off during radio operation.
