# CB SSB Stereo · ESP32 V2

**A half-duplex stereo transceiver for the original dual-core ESP32.** The transmitter places left audio in the lower sideband and right audio in the upper sideband. A second radio running this project's independent-sideband (ISB) firmware recovers both channels.

V2 adds a hybrid gain control to the direct I/Q transmitter. On the test board, the final profile raised the received level by **3.1 dB** at APWR 63 compared with digital attenuation alone. The ESP32 and ESP32-S3 exchanged audio in both directions on channel 07.

[Arduino sketch](ESP32v2.ino) · [Universal control panel](../CB_SSB_STEREO-UniversalV1.html) · [ESP32-S3 firmware](../ESP32S3v1/README.md)

## Build and connect

| Setting | ESP32 V2 |
|---|---|
| Arduino target | ESP32 Dev Module, dual-core Xtensa LX6 |
| Board package | Arduino-ESP32 **3.3.12** with ESP-IDF 5.5.5 |
| CPU and flash | 240 MHz, 4 MB flash on the test board, DIO at 80 MHz |
| Partitions and memory | Arduino `default`, PSRAM disabled |
| Serial link | UART0, TX on GPIO1, RX on GPIO3, 1,500,000 baud, 8N1 |
| Tuning range | 2,401–2,482.5 MHz |

Keep `ESP32v2.ino`, `build_opt.h` and the entire `src/` directory together. The firmware uses private PHY functions from the pinned board package. To reproduce the Windows build, install that package and run the following from the project root.

```powershell
python build_isb.py ESP32v2
```

The script creates `build-esp32/ESP32v2.ino.bin` without opening a serial port. For an Arduino IDE upload, select the settings above and close the browser's serial connection first. For the packaged binaries, follow the ESP32v2 flash map. The classic bootloader starts at `0x1000` and the application starts at `0x10000`.

## First link

1. Open the downloaded [Universal V1 HTML](../CB_SSB_STEREO-UniversalV1.html) in a desktop browser with Web Serial support. Open one tab per radio and use **PORT** to select each USB-to-UART bridge.
2. Select **07** on both radios, **2,442.3125 MHz**. Set **HQ**, **RX Fine Tune = 0 Hz**, **SQ = 0** and **TX Power = APWR 63**.
3. On an RF test bench, hold **PTT** on just one radio. Look for `ISB SYNC ACQUIRED` on the receiver. Release **PTT** before trying the other direction.

The green RX indicator means the audio path is open. In HQ mode the receiver generates the RDS text locally, so the display can show `ISB SEARCHING` while the radio is still looking for a signal.

## How the original ESP32 keeps time

The [transmit loop](src/service.cpp) divides each 36 kHz stereo sample into four time slots. One core handles the serial stream, the 511-tap Hilbert transform, interpolation and radio writes. The runtime parks the other core during the timed section to give the active core exclusive access to the DPORT registers.

- **Transmit** — The [DSP](src/Dsp.h) delays `L + R` by 255 samples and applies the Hilbert filter to `R − L`. It adds a center reference and a marker 17.5 kHz below center. The phase accumulator compensates for the classic ESP32 synthesizer's frequency grid.
- **Direct I/Q** — The [PBUS driver](src/IqTx.cpp) writes the two 9-bit TXDC controls in sequence around their calibrated centers. The CPU cycle counter schedules 144,000 pairs per second. A timeout shuts down the transmit path if the bus stops responding.
- **Receive** — The [hardware I/Q estimator](src/Estimator.h) supplies 40,000 pairs per second. Automatic gain control, reference tracking and [sideband separation](src/Demod.h) turn these samples into stereo PCM12.

The [runtime](src/arduino_runtime.cpp) disables the task and interrupt watchdogs and masks interrupts during critical sections. Keep the board dedicated to the radio. Concurrent Wi-Fi, Bluetooth and other time-sensitive workloads have not been qualified.

## How V2 sets the transmit level

**APWR is an attenuation index.** Zero gives the highest drive in the selected profile. Each step adds a nominal 0.125 dB of attenuation, up to 191. The firmware chooses a compatible entry from the classic ESP32's 16-stage table, retains the baseband gain and its TXDC calibration, and applies the remaining attenuation digitally. It never selects an RF stage above the one chosen by the PHY.

The default profile adds 3 dB of digital drive only at **2,442,312,500 Hz**, with bank 1 and hybrid mode enabled. A shared limiter reduces both axes together to preserve phase and leave two codes of headroom. Other frequencies use zero extra drive.

Close the HTML connection before using a terminal. Send `STOP`, then issue one command per line with an LF ending. Settings revert on reset.

| Command | Effect |
|---|---|
| `ISB?` | Look for `OK ISB ESP32 R2`. |
| `HYBRID 0` / `HYBRID 1` | Compare native RF gain with digital attenuation against the default split between RF and DSP. Mode 0 also disables extra drive. |
| `DRIVE8 0` / `DRIVE8 24` | Remove or restore the digital supplement. Valid settings range from 0 to 24 in eighths of a dB. |
| `BANK 1` / `BANK 2` | Select the TXDC pair. Bank 1 is the default. |
| `IQPROBE 63` | Check channel 07 TXDC readback with the transmit clocks off. |
| `DIAG` | Read the last stream's timing, gain settings, limiter activity and errors. |

For example, the final APWR 63 run reported `coarse8=50` and `digital8=13`. Together they account for the requested 63 steps. The separate `applied8=24` field records the channel-specific supplement. In `TXIQ`, `peak` measures lateness in CPU cycles. Use `TXPOWER peak_code` for signal excursion and `TXIQ clip` for quantizer clipping.

## Bench results

A HackRF Pro at fixed gain measured two tones on channel 07. The table shows received levels in dBFS on the same setup. It cannot establish absolute transmit power in dBm or range.

| APWR 63 profile | Left, 1 kHz | Right, 3 kHz |
|---|---:|---:|
| Digital attenuation only | −29.16 | −29.13 |
| Hybrid, extra drive off | −29.05 | −29.02 |
| Hybrid, default drive | **−26.10** | **−26.07** |

Most of the increase came from the digital supplement. With this ESP32 transmitting and the S3 receiving, median channel separation reached **50.6 dB at 1 kHz** and **57.9 dB at 3 kHz**. These are short two-tone measurements. Full-band separation and long-duration operation remain unverified.

## Check a board without transmitting

Install `pyserial`, replace `COM28` with the board's port and run the following from the project root. The dry test exercises the audio pipeline in RAM. It does not measure RF power.

```powershell
python test_isb.py --port COM28 info
python test_isb.py --port COM28 probe --apwr 191
python test_isb.py --port COM28 rx --frames 1000 --profile HQ
python test_isb.py --port COM28 dry --frames 333 --apwr 63
```

If the port opens but no audio arrives, close any second serial client and check that the bridge supports 1.5 Mbaud. For `ERR ISBTX`, read `DIAG` before resetting. Check `under` for missing input, `late` for missed deadlines and `reason` for a hardware setup failure.
