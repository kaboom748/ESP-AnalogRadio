# CB SSB Stereo · ESP8266 V2

**A 2.4 GHz half-duplex stereo transceiver for the Wemos D1 mini.** This version keeps the E20 receiver and the original SSB gain profile for the Universal V1 control panel. It adds a second RF setting for a single bench comparison and reports whether the transmitter restored the radio registers afterward.

**Tested on an ESP8266EX.** The board exchanged stereo audio in both directions with an ESP32-S3 V1 and an original ESP32 V2. The normal browser profile uses RF code 63. A separate one-stream comparison at APWR 191 measured about 6 dB more received tone level with RF code 127.

[Arduino sketch](ESP8266v2.ino) · [Universal control panel](../CB_SSB_STEREO-UniversalV1.html) · [Radio driver](Radio.h)

## Build for the D1 mini

| Arduino setting | Value |
|---|---|
| Board package | ESP8266 by ESP8266 Community **3.1.2** |
| Board | LOLIN(WEMOS) D1 R2 & mini |
| CPU | 160 MHz |
| MMU | **16 KB cache + 48 KB IRAM (IRAM)**, without a second heap |
| Flash | 4 MB, 2 MB filesystem, DIO at 40 MHz |
| Upload speed | 115,200 baud |
| Runtime serial link | UART0, TX on GPIO1, RX on GPIO3, 1,500,000 baud, 8N1 |
| Dial frequencies | 2,401–2,482.5 MHz |

Keep all the headers beside `ESP8266v2.ino`. Select the settings above before compiling in the Arduino IDE. On Windows, the project also includes a Python build script that uses the installed ESP8266 package. Run it from the project root.

```powershell
python build_8266.py
```

The script checks that critical routines fit in IRAM and that buffers stay clear of the memory reserved for E20 capture. It produces one image, `build-esp8266/ESP8266v2.ino.bin`, for address `0x0`. Close the browser's serial connection before uploading.

## Check the board before opening the panel

Open a serial terminal at **1,500,000 baud** with LF line endings. Send one command per line.

```text
STOP
STATUS
ISB?
DIAG
```

Look for a line beginning with `OK ISB HQ2 safe=1 cpu=160 rx=E20` and ending in `rev=2`. The inherited `OPEN13` monitor identifier can appear in this line. If `safe=0` appears, check the CPU frequency, SDK and ROM compatibility, and the idle radio state. The firmware also clears this flag if it cannot restore the radio after a transmission.

Close the terminal. Open [Universal V1](../CB_SSB_STEREO-UniversalV1.html) locally in a desktop Web Serial browser. Select **PORT** and choose the D1 mini. Start with **channel 07, 2,442.3125 MHz**, **HQ**, **RX Fine Tune = 0 Hz** and **SQ = 0**. Use a second ISB radio as the source on a suitable test bench. Look for `ISB SYNC ACQUIRED` in the locally generated RDS display. Only one radio should hold **PTT** at a time.

## How audio moves through the ESP8266

- **Receive** — The [E20 capture path](Receive.h) reads two signed 10-bit components and uses six gain settings. The receiver uses a nominal 400 kHz intermediate frequency and sends 40 kHz stereo PCM12 to the browser.
- **Transmit** — The [DSP](Dsp.h) uses a 511-tap Hilbert transform to put the left channel in the lower sideband and the right channel in the upper sideband. It interpolates 36 kHz audio by four and adds the center reference and the −17.5 kHz marker.
- **Timing** — The [stream loop](Stream.h) schedules 144,000 I/Q pairs per second using the CPU cycle counter. It writes I and Q sequentially through two 7-bit TXDC controls. A 64-frame ring buffers audio, with a 48-frame credit window and a normal prefill of 32 frames.

The driver reads the two calibrated BB20 centers for each transmission. Both must fall between 16 and 111. The maximum excursion on either axis is `min(40, cx, cy, 127 − cx, 127 − cy)`. This keeps the two axes within their available range even when their centers differ.

## What the two gain profiles mean

| Host request | Baseband code | RF code | Scope |
|---|---:|---:|---|
| `TXFLOW` or `TXPCM` | 20 | 63 | Regular Universal V1 operation |
| `TXFLOW19` | 20 | 127 | One experimental stream from a custom host |

**APWR 63 and RF code 63 are independent settings.** APWR controls digital attenuation in nominal 0.125 dB steps. Zero is the highest digital drive and 191 is the lowest. The RF code selects a hardware setting. Neither value specifies output power in dBm.

The HTML uses the regular profile. On an isolated or suitably attenuated bench, a custom host can compare the two profiles by sending the same PCM12 data at the same APWR. While `RXPCM` is selected, substitute `TXFLOW19 191` for `TXFLOW 191` for one stream. Keep the receiver selected until the request and honor the cumulative PCM credits. Both requests require binary PCMT audio frames. The next ordinary PTT uses RF code 63 again.

The earlier carrier and FM tests used different starting conditions. This SSB firmware already uses BB20. The measurements below compare both SSB profiles at the same APWR on the same board.

## Bench results · December 21, 2026

The board on COM37 was an ESP8266EX with a 26 MHz crystal and 4 MB of flash. The 302,448-byte application matched the ESP8266v2 image in the project archive before upload. Flash verification passed both after programming and after the radio tests. The final reboot reported `safe=1 cpu=160 rx=E20` and `rev=2` with the transmitter idle.

### Stereo link in both directions

All four tests used channel **07** at **2,442.3125 MHz**, the **HQ** profile, zero fine tuning and **APWR 63**. Each transmitter sent 300 PCM12 frames, or 900 ms of audio, with 1 kHz on the left and 3 kHz on the right. The ESP8266 used its normal RF 63 profile.

| Transmitter → receiver | Left separation at 1 kHz | Right separation at 3 kHz | Accepted windows |
|---|---:|---:|---:|
| ESP8266 V2 → ESP32-S3 V1 | 41.70 dB | 41.30 dB | 57 |
| ESP32-S3 V1 → ESP8266 V2 | 39.00 dB | 34.15 dB | 54 |
| ESP8266 V2 → ESP32 V2 | 35.10 dB | 34.85 dB | 44 |
| ESP32 V2 → ESP8266 V2 | 47.00 dB | 46.70 dB | 50 |

Separation compares each tone's amplitude in its intended channel with its leakage into the opposite channel. Each value is the median over overlapping 30 ms windows spaced 15 ms apart. Accepted windows had ten locked frames, no clipped PCM samples and both wanted tones above 50 PCM codes. The results include the receiver and its gain control. They cover two frequencies on one channel.

All four streams completed with `u=0 f=0`. On both outgoing ESP8266 runs, the transmitter processed 32,400 stereo input pairs and reported zero underruns, missed deadlines and quantizer clips. Its measured TXDC centers were `cx=87` and `cy=51`, with a common span of 40 codes. The firmware reads those values from each board.

A separate serial check verified consecutive `PCMR` records in **HQ** (1,000 frames), **ROBUST** (334) and **MONO** (334). No frames dropped and no receive faults were reported. The stereo tests used Python to exercise the panel's serial protocol. Browser playback and long-duration operation remain untested.

### RF profile comparison

The HackRF Pro received five short transmissions with the same gain settings. Each carried 64 frames of the same two tones, with a peak of 700 out of 2,047 codes per channel. The table gives received levels in **dBFS**. BB stayed at 20 throughout.

| Host command | RF code read back | Left tone | Right tone |
|---|---:|---:|---:|
| `TXFLOW 63` | 63 | −45.95 | −46.00 |
| `TXFLOW 127` | 63 | −53.74 | −53.82 |
| `TXFLOW 191` before comparison | 63 | −61.76 | −61.51 |
| `TXFLOW19 191` | 127 | **−55.49** | **−55.57** |
| `TXFLOW 191` after comparison | 63 | −61.71 | −61.39 |

At **APWR 191**, the experimental stream raised the left tone by **6.2 dB** and the right tone by **5.9 dB** relative to the mean of the two surrounding standard readings in dBFS. The following regular stream returned to RF 63 without a reboot. Both profiles reported `checked=1` and `restored=1`.

The stronger setting also raised local oscillator leakage. At APWR 191, the measured LO line reached −52.81 dBFS during the experimental stream, above either wanted tone. The comparison establishes a change in received level only. It does not establish better audio quality, absolute power in dBm, range or the same gain at other APWR settings. **The HTML continues to use RF 63.**

<details>
<summary>HackRF Pro measurement settings</summary>

The receiver was tuned to 2,441.3125 MHz at 8 MS/s with a 3.5 MHz baseband filter, LNA gain of 24 dB, VGA gain of 26 dB and the amplifier off. The analysis tracked the reference, marker and both sidebands in 20 ms Hann windows. Each tone used seven 50 Hz bins with a 1.5-bin bandwidth correction. Each reported value is the median of five central, unclipped windows with a consistent spectral pattern.

Preliminary captures with a weak signal or an isolated interfering burst failed the selection criteria. The table uses the repeated measurements with the same receiver settings and selection procedure for all five rows.

</details>

## Interpret the last stream

After the board returns to receive mode, send `STOP` and `DIAG` from the same serial session.

| Field | Meaning |
|---|---|
| `TXPOWER requested`, `rf`, `bb` | Requested RF code and the RF and baseband codes read back from the chip. |
| `checked=1` | The transmitter passed its setup checks before streaming. |
| `restored=1` | The driver verified radio state restoration after streaming. |
| `TXIQ cx`, `cy`, `span` | Measured centers and common maximum excursion. |
| `TXIQ clip`, `TX under`, `TX late` | Quantizer clipping, missing audio and timing overruns. |

Both `checked` and `restored` start at zero. Read them after a real stream. If a build fails an MMU check, choose the **IRAM** option and verify that [IsbPlatform.h](IsbPlatform.h) is present. The ESP32-specific `IQPROBE` and `DRYFLOW` tests are unavailable on this target.
