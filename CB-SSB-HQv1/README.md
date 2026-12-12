<img width="569" height="837" alt="Capture d’écran 2026-12-12 142144" src="https://github.com/user-attachments/assets/2a6ff875-d620-45ec-bc4e-8f368e2d0c19" />
<mark> BÊTA VERSION </mark>
<img width="1024" height="1024" alt="433658996_1106001710668766_3175596967996827478_n" src="https://github.com/user-attachments/assets/899a7942-caf8-4af2-9009-d3868c550cee" />

 
# C.B. SSB HQ

Experimental 2.4 GHz single-sideband transceiver for two ESP8266 WEMOS D1 mini boards. The project combines the wiring and two-board split of WEMOS SPI v2 with the polar transmitter of SSBTestv1 and the complex receiver of SSB Receiver HQ. The RF board starts transmission when its audio queue is ready. The controller measures frequency error while the program is on air.

## Install and connect

| Board | Arduino sketch | Role | Example bench port |
| --- | --- | --- | --- |
| Controller | [SsbHqController.ino](firmware/SsbHqController/SsbHqController.ino) | Web Serial, SSB receive, SPI master, and live transmit frequency measurement | COM28 |
| Radio | [SsbHqRadio.ino](firmware/SsbHqRadio/SsbHqRadio.ino) | SPI peripheral and SSB RF modulator | COM27 |

Use **Arduino ESP8266 core 3.1.2**, board **LOLIN(WEMOS) D1 R2 & mini**, **160 MHz** CPU, **4 MB flash with a 1 MB filesystem**, DIO at 40 MHz, and **48 KB IRAM / 16 KB cache**. The CLI board identifier is `esp8266:esp8266:d1_mini:xtal=160,eesz=4M1M,mmu=4816`. Open each sketch from its named folder. Upload through its own USB cable, substituting the ports assigned by your computer.

The two compiled ESP8266 images write at `0x0` on the corresponding D1 mini. Verify them against [SHA256SUMS.txt](SHA256SUMS.txt).

```sh
esptool --chip esp8266 --port COM28 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/SsbHqController.bin
esptool --chip esp8266 --port COM27 --baud 460800 write-flash --flash-mode dio --flash-freq 40m --flash-size 4MB 0x0 bin/SsbHqRadio.bin
```

| Signal | Controller | Radio |
| --- | --- | --- |
| SCK | D5 / GPIO14 | D5 / GPIO14 |
| MOSI | D7 / GPIO13 | D7 / GPIO13 |
| MISO | D6 / GPIO12 | D6 / GPIO12 |
| CS | D1 / GPIO5 | D8 / GPIO15 |
| Ground | GND | GND |

Use short 3.3 V SPI leads, two USB supplies and a common ground. Leave their 5 V pins unjoined. Keep the radio's D8 low during boot. Both sketches in this project use the SSB protocol and must be installed as a pair.

## Use the radio

1. Open [CB_SSB_HQ-Universal16v6.html](CB_SSB_HQ-Universal16v6.html) directly in Chrome or Edge. If microphone permission is blocked, serve the directory on localhost or HTTPS.
2. Connect to the **controller** at **1,500,000 baud, 8N1**. The radio's optional USB diagnostics use 115,200 baud. The UI checks the controller's firmware identity and starts reception.
3. On the original V16v6 faceplate, open **RX MODE** and select **USB** (upper sideband) or **LSB** (lower sideband). This sets the sideband in both directions. Use the channel selector, audio passband and RX fine tuning to listen to standard SSB signals.
4. The HTML opens at **12 kHz · RX + TX**. Choose the voice profile for narrower reception and transmission. The two TX pilot switches start on, and **Track carrier drift** starts off. Changes apply from the next PTT.
5. Hold PTT with an enabled microphone or select a mono source file. The nominal transmitter reference is **2,442.312500 MHz**. To use AFC, enable carrier tracking and both pilots. With its default receiver reference, the controller tracks drift relative to the first confirmed pair and limits changes to ±1.5 kHz around the configured TX trim. With a calibrated receiver reference, it can track an absolute carrier target. Use a controlled RF coupling path and an output level that avoids clipping the controller's I/Q.

The controller accepts `MONITORGAIN <RF 0..6> <VGA 0..7>` while idle for bench gain adjustment. The radio reports register writes across `TONE1` and `TONE2`, missed audio deadlines, underruns and SPI CRC failures at the end of a run.

Use the idle commands `TXTRIM <Hz>` and `RXREF <Hz>` to apply corrections measured for the particular transmitter and receiver. `TXTRIM` sets the TX synthesizer correction. `RXREF` applies a receiver clock correction through the analog LO and residual digital tuning. `RXREF AUTO` selects tracking relative to the first confirmed pilot again. The settings are held until the controller reboots. A pilot lock by itself measures frequency relative to the receiving WEMO.

The Easy and Advanced views share the manual and latched PTT, microphone and speaker controls, APWR, channel presets, fine tuning, squelch, and the DTMF keypad. Advanced tools include a five-band EQ, limiter, WAV and packed PCMR exports, and a receive diagnostic. The TX firmware uses channel 7. Other presets tune the receiver.

## V16 serial audio

The controller uses the FM V16 frame markers, little-endian sample indices, signed PCM12 packing, and cumulative flow control on the 1.5 Mbaud USB serial link. Both streams carry one audio channel. Two consecutive samples share three bytes. Neither frame carries RDS.

| Direction | Mode | Payload cadence | Frame |
| --- | --- | --- | --- |
| Browser to controller | PCMT | 108 mono samples at 36 kSa/s every 3 ms | 4-byte marker, 4-byte sample index, 162 audio bytes |
| Controller to browser | PCMR | 120 mono samples at 40 kSa/s every 3 ms | 4-byte marker, 4-byte sample index, 2-byte signal level, 180 audio bytes |

PCMT flow grants are cumulative frame counts. The controller repeats its last grant to recover from a missed status line. `STOP` drains complete TX frames and returns to reception. `ABORT` cancels a stalled TX session on the same serial connection. The browser identifies the matching controller before starting RX.

The page sends `TX <kHz> <USB|LSB> <APWR> <width> <pilot mask> <AFC>` at PTT start. Mask bit 0 enables the carrier-frequency marker and bit 1 enables the 12 kHz marker. AFC uses `0` for hold and `1` for tracking. For example, the default transmission at APWR 110 starts with `TX 2442312 USB 110 12000 3 0`. Commands that omit the new fields still work. A fresh controller starts in `TXAFC HOLD` for legacy commands, and an idle `TXAFC AUTO` or `TXAFC TRACK` enables matching legacy behavior.

## Signal and frequency correction

**Transmit.** The controller builds a 36 kSa/s complex analytic signal. The HTML defaults to the wide profile of 100 Hz to 12 kHz. The voice profile covers 200 Hz–2.8 kHz. The SPI stream carries quantized envelope and phase increments at the same rate. The RF board chooses the sign once to place speech in the selected sideband. Its polar modulator comes from `SSBTestv1/B2_SSB_LIVE_SERIAL_HIFI.ino`. It integrates fractional phase error in CPU cycles and compensates it with timed pulses at K+1 or K−1 around the nearest tuning word K. The original ASK accumulator shapes the RF envelope. The radio applies the same tuning word, ASK value and gate to `TONE1` (`0x600005B8`) and `TONE2` (`0x600005BC`) with two consecutive stores, as in the WEMOS FM stereo transmitter. Both NCOs carry the same mono SSB signal. Each NCO applies 6.02 dB of digital attenuation before summing, with a 127-step ASK limit at very low envelopes. The controller holds the RF phase through short envelope minima during PTT. The RF board services SPI between bursts and slews the center-frequency correction without resetting the phase state.

**Receive.** The controller captures I/Q with the SSB Receiver HQ estimator at 96 kSa/s. It decimates to 48 kSa/s complex, applies the tuning and sideband selection, filters the selected audio passband, and sends 40 kSa/s mono PCM12 to the page. The browser plays the audio and applies the listening controls.

**Drift.** When enabled, each RF marker stays on throughout PTT, including silence. One marker sits at the nominal tone position of 0 Hz. The other is 12 kHz above it in USB and 12 kHz below it in LSB. With AFC and both markers enabled, the controller centers its TX monitor between them and confirms their spacing and orientation before transferring a signed correction over SPI. It holds the last correction when AFC is off, a marker is disabled, or a pair is lost during acquisition. With a calibrated receiver and transmitter seed, the controller looks for the pair within ±5 kHz, then limits fine adjustments to 35 Hz when it is within 500 Hz of the target. In RX audio, a high-pass filter removes the zero-frequency component and the wide profile applies a notch around 12 kHz. The absolute carrier requires calibration to an independent receiver's reference.

## Validation

- The Chrome file-URL test verified the 36 kHz microphone worklet, the 40 kHz playback worklet, mono PCM12 framing, retuning, TX flow control and the return to RX with a simulated serial port.
- Bench serial tests read contiguous 40 kSa/s PCMR at 1.5 Mbaud. The TX DSP tests verified both pilot tones, the voice response and opposite-sideband rejection with fixed-point arithmetic.
- On synthetic USB and LSB tones, the revised receiver is within 0.11 dB of the original mid-band output level. The 2.8 kHz receive profile attenuates a synthetic 3.2 kHz tone by 66.6 dB, compared with about 6 dB on the preceding PCM12 firmware and 78 dB in the original receiver.
- The transmitter uses fractional interpolation to align its RF envelope with the phase increment. The wide profile is selectable alongside the voice profile.

### B2 dual-NCO bench results

The USB comparisons used the same 1.0 and 1.7 kHz PCM12 test tones, fixed frequency correction and the same HackRF gain settings. Higher opposite-band rejection means less unwanted energy in the mirror audio band from 300 Hz to 2.8 kHz. The fixed-trim measurement tracks the carrier separately in each analysis window.

| B2 radio configuration | APWR | Wanted USB pair | Integrated opposite-band rejection |
| --- | ---: | ---: | ---: |
| One NCO | 110 | −28.4 dBFS | 39.6 dB |
| Two NCOs, full digital level | 110 | −22.4 dBFS | 32.6 dB |
| Two NCOs, lower analog output | 135 | −28.7 dBFS | 32.5 dB |
| **Two NCOs, 6.02 dB digital attenuation per NCO** | **110** | **−28.7 dBFS** | **38.8 dB** |

The full-level prototype completed 18 seconds in USB and LSB, with 648,000 played samples per run and zero missed audio deadlines or underruns. The SPI link recovered 824 CRC errors in USB and 1,349 in LSB. The controller returned to contiguous 40 kSa/s mono PCM12 reception after each run.

After offline carrier-phase correction, the ratio of the wanted USB tones to residual energy within the wanted audio band was 31.0 dB with digital attenuation, versus 28.3 dB with one NCO. That two-tone result uses a HackRF capture and measures residual energy from 300 Hz to 2.8 kHz.

With the final digital level at APWR 110, the 18-second LSB run played 648,000 samples and completed 15.52 million RF register writes with zero missed audio deadlines or underruns. The SPI link recovered 1,403 CRC errors. The controller locked to the marker pair in 0.77 s and returned to contiguous 40 kSa/s reception after TX. The markers persisted through three seconds of silent PCM. The HackRF measured 11,999.865 Hz median spacing and a median carrier offset of +46 Hz from the nominal 2,442.312500 MHz. The wanted LSB tones measured −28.4 dBFS with 40.0 dB integrated opposite-band rejection. The bench used `TXTRIM 26330` and `RXREF 38820` for this pair of boards. These values are volatile and specific to the bench references.

The 18-second USB run at the same settings also played 648,000 samples, with 13.94 million RF register writes, zero missed audio deadlines and zero underruns. The SPI link recovered 1,287 CRC errors and contiguous PCM12 reception resumed. During the tone segment, the HackRF measured 38.9 dB integrated opposite-band rejection. Both markers were visible through the silent tail when measured around the tracked carrier, with 11,999.873 Hz median spacing and +209 Hz median absolute carrier offset. The controller first locked after 1.12 s and briefly reacquired the pair during the run.

### Previous PDM18 modulator

- The 27-second USB bench run at APWR 110 completed 972,000 audio samples and 17,496,000 PDM cells with zero missed deadlines and zero underruns. The link recovered 128 SPI CRC errors. The controller returned to 40 kSa/s PCM12 receive on the same serial port.
- During that run, the HackRF detected RF energy for 26.5 seconds. Before the pilot loop changed the trim, the carrier was about 960 Hz above nominal. The earlier firmware steered it to approximately 39.2 kHz below nominal by treating its uncalibrated receiver as an absolute reference. The estimate of about +39.23 kHz receiver correction is specific to this pair and still needs an independent bench check.
- At APWR 110, separate 18-second USB and LSB wide-profile runs showed both continuous markers on the HackRF. Each included four seconds of silent PCM. The median measured spacing was 11,999.88 Hz in both directions. The RF board played 648,108 samples and 11,665,944 PDM cells per run with zero missed deadlines and zero underruns, recovering 26 and 43 SPI CRC errors. The controller detected the pair in about 0.77 seconds on both sides and reported errors of about 10 and 15 Hz at the end, relative to its receiver reference.
- A calibrated USB check used `TXTRIM 25662` and `RXREF 38730` for this particular pair. The two markers persisted through the nine-second check and its silent tail. Relative to the HackRF and the nominal 2,442.312500 MHz center, the median carrier offset was +27 Hz, with a range of −206 to +69 Hz. These bench corrections are volatile.

### Previous 24 kSa/s prototype

- Both original sketches compiled on Arduino ESP8266 3.1.2 with the board settings above.
- The flashed controller returned its SSB firmware identity at 1.5 Mbaud. Two 350 ms receive runs each delivered 263 valid IQ10 frames with zero serial CRC errors and zero missing frames. The estimator marked 37 and 36 individual I/Q samples invalid in those runs.
- At APWR 185, separate two-second USB and LSB runs each completed 48,000 audio samples and 864,000 PDM cells, with zero missed cells, SPI CRC errors or underruns. Reception resumed after both runs.
- At APWR 150, a 3.5-second USB repeat completed 84,000 samples and 1,512,000 PDM cells with the same clean RF scheduling counters. An earlier pass was interrupted after a malformed UART credit line. Pilot lock was not observed at the two tested power settings.
- A fixed-point model of the acquisition algorithm exercised 24 pilot cases across both sidebands, including ±25.5 kHz offsets, a slowly changing offset and missing samples. It also kept the correction unarmed on a lone tone. These are digital simulations.

To qualify the PCM12 release, repeat cold-start USB and LSB runs against an independent 2.4 GHz SDR reference after calibrating the controller's frequency reference. Measure the residual RF error, wanted and opposite sideband levels, SINAD and deadlines. Physical microphone capture, receive sensitivity and interoperability with a third-party SSB radio also need qualification.

[Project license](LICENSE) · [ESP-AnalogRadio](https://github.com/kaboom748/ESP-AnalogRadio)
