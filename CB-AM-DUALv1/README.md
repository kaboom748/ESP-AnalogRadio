BÊTA-VERSION STEREO (use AM MONO TX)
"Je ne passerai pas plus de temps que ça sur ce projet AM, c'Est seulement une preuve de concept. Il y aurait moyen d'optimiser ça mieux que ça.... MAIS je me concentre sur la FM stéréo et un peu sur le ISB Stéréo"


<img width="1065" height="881" alt="Capture d’écran 2026-12-21 222000" src="https://github.com/user-attachments/assets/7401e7d0-5655-4425-b989-3e9c4b0a2467" />
# CB AM Dual HQ · paired NCO + ASK · build 2.2

**One transmitter, two content modes.** Both hardware oscillators use the same instantaneous frequency and the same digitally controlled amplitude. Every ASK code is the nearest integer to that instant's requested attenuation. ASK has no pulse-density modulation, no dither and no error accumulator. Both gates stay closed until transmit is requested.

[Universal HTML](CB_AM_DUAL-UniversalV1.html) · [Operating guide](OPERATION.md) · [Bench results](bench/README.md) · [File hashes](SHA256SUMS.txt)

## Version 2.2

Use 2.2 at both ends for stereo. Version 2.1 used a 20 kHz pair. The new 24 kHz spacing leaves a nominal 6 kHz gap between the ±9 kHz passbands. This is a design margin, not an interference-free region. The USB format and stereo controls are unchanged. Open the bundled panel for the correct frequency limits and drift display.

An adaptive receiver estimates the conjugate image of the tracked carrier, checks for wanted AM sidebands and subtracts a bounded complex correction before downconversion. It freezes adaptation at ambiguous beat frequencies. A five-phase FIR converts both demodulated lanes together from 48 to 40 kHz. The output limiter follows that conversion. The D1 also accounts for measured NCO write lateness in its phase estimate.

## Original stereo panel

The AM stereo panel restores the SSB vectorscopes, the KABOOM748 display demo, PCM stereo blend curves, adaptive level controls, EQ, diagnostics, KleAR and the original local RadioText layout. Dual AM uses its own handshake and audio filter. The TX selector sends stereo or mono over the same two NCOs. Incoming audio follows the receiver profile independently.

The firmware now estimates the oscillator slope during carrier acquisition. On a change of L/R assignment it updates the reported frequency immediately. When one carrier disappears, mono follows the surviving signal. The HTML distinguishes a locked AM carrier from a validated pair by reading the 16 Hz right-channel ID in AD01. It never reads a stereo flag from the signal-strength field alone.

## What a receiver hears

| Transmitted signal | Ordinary selective AM detector | Dual v1 receiver |
| --- | --- | --- |
| Stereo, dial frequency | Left only | Left and right after pair identification |
| Stereo, dial + 24 kHz | Right only, with a low-frequency ID | Set the dial to the lower carrier for stereo |
| TX Mono, dial frequency | Average of left and right | Same mono signal in both speakers |
| Unpaired conventional AM | The tuned station | The tuned audio in both speakers |

Each frequency has a continuous carrier during TX and two sidebands. A standard AM envelope detector can recover either channel separately if its RF front end covers the frequency and its filter rejects the adjacent channel. Pair recognition is specific to this project. It does not require a C-QUAM or ISB decoder. A listener tuned to one side of a stereo program can miss content panned to the opposite side. Use TX Mono for a complete mix on one frequency.

**Frequency limits.** Channel 07 uses 2442.3125 and 2442.3365 MHz. The C5 also supports a pair at 5745.000 and 5745.024 MHz. A medium-wave broadcast radio needs frequency conversion. The channel numbers are project presets. These devices do not transmit directly on the AM broadcast band or 27 MHz CB.

**Experimental RF output.** Use an isolated, attenuated test path. Images, harmonics and intermodulation products remain. The measurements cover specific boards and presets, with different receiver gains. They do not establish output power in dBm, a certified emission mask or analog phase alignment.

## Targets

| Target and guide | CPU | Flash | UART0 TX / RX GPIO | Verification |
| --- | ---: | ---: | --- | --- |
| [ESP32 Classic](ESP32v1/README.md) | 240 MHz | 4 MB | 1 / 3 | Installed and verified on COM28 |
| [ESP32-S3](ESP32S3v1/README.md) | 240 MHz | 16 MB | 43 / 44 | Compiled only, hardware test pending |
| [ESP32-C5](ESP32C5v1/README.md) | 240 MHz | 8 MB | 11 / 12 | Installed and verified on COM36 |
| [ESP32-C6](ESP32C6v1/README.md) | 160 MHz | 8 MB | 16 / 17 | Compiled only, hardware test pending |
| [ESP8266EX / D1 mini](ESP8266v1/README.md) | 160 MHz RX / 320 MHz TX | 4 MB | 1 / 3 | Installed and verified on COM37 |

## Installation

1. Choose the matching folder under `firmware/` and check the actual chip, flash size and partition map. Each folder contains the complete set of files and offsets in `flash_args.txt`. Do not mix images between targets.
2. For a new board, open a shell inside that firmware folder. Replace CHIP with esp32, esp32s3, esp32c5, esp32c6 or esp8266 and PORT with the correct UART. With esptool 5, use `esptool --chip CHIP --port PORT write-flash @flash_args.txt` in Command Prompt. This installs the supplied layout and overwrites the listed regions. Check the offset list first. A full install replaces boot and partition data on ESP32 targets.
3. An application-only update on ESP32 targets at 0x10000 requires the matching bootloader, partition map and selected application slot. This was checked on COM28 and COM36. The ESP8266 image starts at 0x0. Use `verify-flash` with the same offsets and files after writing.
4. Open [the local HTML](CB_AM_DUAL-UniversalV1.html) in a Web Serial browser. The UART rate is 1,500,000 baud. Use the [guide](OPERATION.md) to select the board and tune the receiver. Other firmware families have different command and audio semantics.

To rebuild on Windows, install the exact Arduino package in the target guide, then run the listed Python command at the project root. The builders use the local Arduino15 toolchains. They do not open serial ports. The binaries in `firmware/` are snapshots of this build. New builds go to separate `build-*` directories.

## Audio and radio design

- **Audio input.** The live panel processes independent L/R channels, rejects DC and low-frequency marker interference, applies matched band limiting and links the peak limiter to preserve balance. Default emphasis is flat. Use matched emphasis settings at both ends if desired. Direct PCM clients must supply prefiltered audio.
- **Passband.** HQ targets 9 kHz per side. The panel uses a 321-tap low-pass stage with a 9.5 kHz nominal cutoff and a 10 kHz stopband target. At ±9 kHz, the two useful audio bands have 6 kHz between their inner edges for filter transition. ROBUST narrows the receiver to 7.4 kHz.
- **Composite signal.** The two independently modulated AM envelopes are synthesized together at 288 kHz. The instantaneous complex target is L exp(−jθ) + R exp(+jθ), where θ advances at 12 kHz. The target is converted into one phase trajectory and one amplitude. There is no assignment of one oscillator to each audio channel.
- **Frequency timing.** ESP32, S3, C5 and C6 use the shared fine frequency register followed by two matching ASK stores at 288 kHz. ESP8266 uses a pair of consecutive combined frequency and amplitude stores at 1.152 MHz, four per multiplex point. Software schedules one common deadline. The separate amplitude stores do not constitute a hardware latch.
- **Amplitude.** The existing FM APWR, RF and baseband tables remain in use. Each digital attenuation is rounded once to the nearest register value. The D1 uses four envelope interpolation points per 288 kHz interval. All other boards update ASK once per interval. This removes the fractional ASK accumulator while retaining phase tracking and RF clock scheduling. Quantization, clipping at deep nulls and finite phase slew can still produce noise or distortion.
- **Envelope limits.** Each carrier gets up to 85% audio modulation. A smooth 16 Hz ID adds 5% on the right, leaving a nominal minimum envelope of 10% at the most negative excursion. TX Mono averages the two inputs and uses one carrier with no ID. Both stereo carriers share the available peak drive.
- **Receiver.** One 48 kcomplex sample/s capture feeds a tracking loop and complementary FIR outputs of equal delay. The 24 kHz offset is half the sampling rate. The receiver detects both envelopes and recognizes which side has the ID, even if it acquired the higher carrier first. A 125 ms observation window, a coherence check and a 10.7 ms blend reduce false switches and clicks. Loss of lock, an invalid pair or two consecutive missing ID windows return the audio to mono. Strong spurious low-frequency modulation can mimic an ID.
- **Power.** APWR 63 is the HTML default. APWR 0 requests the highest drive. The response depends on the chip, board and band. Very high attenuation can leave insufficient ASK range. The S3 rejects 191 and the C5 rejects 190 and 191 on 5 GHz. See each target guide for the power law and headroom.

## Serial compatibility

Send `AM?` after reset. Every target reports `build=2.2 tx=NCO2_ASK`. `RFPROFILE?` is a read-only compatibility query. The obsolete loading and test commands have been removed. The words IQ, TXIQ and PDM10_END in legacy telemetry do not select a modulator.

The console reports `OK STATUS CB_AM_DUAL 1`, `OK CAPS AMDUAL` and PCM12 flow control. Use `TXFLOW` for the pair and `TXMONO` for one carrier. Each PCMT record is 362 bytes with 108 signed stereo pairs at 36 kHz. Each PCMR record is 400 bytes with 120 signed stereo pairs at 40 kHz. Both span 3 ms. The AD01 trailer conveys the dual-channel receiver state. A carrier lock alone does not mean stereo. See [dual_check.py](bench/dual_check.py) for frame and credit handling.

## License

See [LICENSE](LICENSE) and the source headers. The hardware-specific radio code depends on the corresponding Espressif packages.


## Related projects

The [mono AM transmitter](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/AMSerialHQv1) uses a single tone generator and a fractional ASK accumulator. The [mono receiver](https://github.com/kaboom748/ESP-AnalogRadio/tree/main/AM-RX-YEAHHHHHv1) is a useful example of envelope detection and audio leveling. Their mono bandwidth and measured gain curves are specific to that signal path. The 24 kHz dual-channel spacing requires a narrower audio band per channel.
