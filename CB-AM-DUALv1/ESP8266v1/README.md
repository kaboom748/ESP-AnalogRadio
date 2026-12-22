# ESP8266EX / D1 mini · Dual AM HQ v1 · build 2.2

[Overview](../README.md) · [Operating guide](../OPERATION.md) · [Universal HTML](../CB_AM_DUAL-UniversalV1.html) · [Radio driver](Radio.h)

**NCO2 ASK is the only live transmit path.** The radio boots idle. Both hardware oscillators reproduce the same composite signal and follow the same frequency command. The stereo information is already in the waveform before it reaches the oscillators.

| Setting | Value |
| --- | --- |
| Arduino package | Arduino-ESP8266 3.1.2 |
| Build clock | 160 MHz |
| Flash layout | 4 MB |
| UART0 TX / RX | GPIO 1 / GPIO 3 |
| Control and audio | 1,500,000 baud, 8N1 via UART bridge |
| Firmware tuning range | 2401–2482.5 MHz |

## Audio and modulation

Open the universal HTML in a Web Serial browser and select the board's UART. Stereo places the left AM carrier at the dial frequency and the right one 24 kHz higher. Leave room for both. The reference is 12 kHz above the dial. TX Mono averages left and right onto a single carrier at the dial.

The transmitter interpolates 36 kHz stereo PCM to 288 kHz. The nominal modulation depth is 85% per channel, with a 5% identifier at 16 Hz on the right. HQ targets 9 kHz audio per side. HQ and ROBUST fall back to mono if the pair cannot be confirmed. MONO forces single-channel reception.

The [timing loop](Stream.h) splits each multiplex sample into four cells at 1.152 MHz. At a 160 MHz bus clock, K2 supplies the nominal 312.5 kHz offset above the LO. The phase controller selects K1, K2 or K3 in 156.25 kHz increments. Each interpolated attenuation is rounded once to the nearest code. Both oscillators use that code. Each cell writes the same K and ASK to TONE1 and TONE2 in two consecutive stores at a common deadline. TONE3 stays off. The two stores do not form an atomic hardware latch.

## Receiver

The internal rate is 48 kcomplex/s. A 24 kHz pair gives an exact half-turn per input sample. A matched complementary FIR separates both channels. The image corrector estimates the mirror component at the tracked IF and checks its consistency before applying a bounded correction. Matched fractional delays return the stereo audio to 40 kHz for the existing PCMR link. Use firmware 2.2 at both ends.

## Power and timing

Select **160 MHz** in the Arduino build settings, 16 KiB instruction cache, 48 KiB IRAM, no second IRAM heap and a 2 MB filesystem. The receiver and TX ring share memory. The firmware checks the ROM and SDK at startup.

The WemosV16SoloOpt FM clock routine changes the CPU to 320 MHz and the peripheral bus to 160 MHz for TX, then restores the original clock and UART divider. This is an experimental overclock above the 160 MHz maximum in the [ESP8266EX datasheet](https://www.espressif.com/sites/default/files/documentation/0a-esp8266ex_datasheet_en.pdf). Module variation and temperature can affect stability.

The FM radio setup uses PBUS bank 1 destinations 2, 7, 1 and 6 with values 1, 95, 127 and 127. It passes raw APWR to the analog scale control. The ASK baseline is zero. The envelope supplies all additional digital attenuation. The firmware checks the programmed stage and restores the saved settings on release.

The phase controller feeds back half its residual. It also corrects the dwell time of each K command from the measured timing error at the register stores. The 48 kHz E20 receiver uses five weighted groups, includes the full intermediate frequency in its phase step, and distributes image estimation over multiple samples. ASK uses a memoryless nearest-code rounding of the Q10 envelope. The ASK range and transition counters sample cell three of each group of four. The deadline and write counters cover every cell.

The panel defaults to APWR 63. Lower values request more drive. APWR 0 requests the maximum. The index gives no absolute power in dBm. Use an isolated, attenuated test setup and measure the spectrum and audio separation at the intended setting. Check for receiver overload and residual spurs.

## Build and install

From the project root on Windows, run `python build_8266.py`. New builds go to `build-esp8266`. The release [application](../firmware/ESP8266v1/ESP8266v1.ino.bin) and [flash offsets](../firmware/ESP8266v1/flash_args.txt) are packaged separately.

Check the chip and layout before installing. The combined ESP8266 image starts at `0x0`. The full install overwrites the listed regions. Follow the [installation guide](../README.md#installation). For the packaged image, run these commands from `firmware/ESP8266v1` in Command Prompt, replacing `PORT` with the actual UART.

```bat
esptool --chip esp8266 --port PORT write-flash @flash_args.txt
esptool --chip esp8266 --port PORT verify-flash 0x0 ESP8266v1.ino.bin
```

## Verify the firmware

With the panel disconnected, send newline-terminated commands on UART0. `STATUS` should return `OK STATUS CB_AM_DUAL 1`. `AM?` should include `build=2.2` and `tx=NCO2_ASK`. `RFPROFILE?` should return `OK RFPROFILE 1`.

After a short transmission, send `DIAG`. Inspect the `DIAG TX` line for `under=0 late=0 fault=0` and `DIAG TXSTAGE` for `applied=1 checked=1`. Expect `safe=1` and `cpu=160` in `AM?` while idle. Send `CLOCKTEST` while idle to exercise the clock change with the tone gates closed. Look for `verified=1 restored=1 writes=0`. After TX, check `DIAG PLL` and `DIAG TXPOWER` for restoration. `DIAG NCO` reports the ASK range, frequency changes and attenuation limiting.


The 2.2 receiver estimates the frequency slope during acquisition and updates the carrier reference in the same step as channel assignment. The universal panel reads the signed AD01 measurement. Send `DIAG` after TX to check `ask_pdm=0 ask_mode=nearest`.
