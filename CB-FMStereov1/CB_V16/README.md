# CB FM Stereo V16

ESP-AnalogRadio stereo FM, RF modulation, and RDS experiments on ESP8266 and ESP32. Use this overview to choose a firmware and its Web Serial page. [Notes originales de l’auteur en français](#notes-originales-de-lauteur)

## Choose a firmware

| Hardware | Firmware | Why use it | Web Serial page |
| --- | --- | --- | --- |
| Two WEMOS D1 minis (ESP8266) | [WEMOS SPI v2 · RAW320 RX3](WEMOS-STEREO-PDM18-SPIv2/README.md) | Latest tested WEMOS pair. The radio captures raw I/Q in RX and transmits in PDM18. The controller reconstructs RX, decodes stereo, and forwards audio and RDS I/Q. | [Universal16v6](CB_FM_STEREO-Universal16v6.html) |
| Two WEMOS D1 minis (ESP8266) | [WEMOS SPI v1.1](WEMOS-STEREO-PDM18-SPIv1/README.md) | Earlier PDM18 duo. The controller handles RX with its hardware I/Q estimator. The second board handles TX. | [Universal16v6](CB_FM_STEREO-Universal16v6.html) |
| One WEMOS D1 mini (ESP8266) | [Solo PDM13 K2 V3](ESP8266_PDM13_K2_320MHz_EXPERIMENTALv3/README.md) | One USB connection for TX and RX. Its 14-tap stereo resampler reduced the 22 kHz multiplex image compared with solo V2. The 320 MHz profile is experimental. | [Universal16v6](CB_FM_STEREO-Universal16v6.html) |
| One ESP32 Classic | [Classic V4](ESP32v4/README.md) | PDM18 and the Classic RF comparison baseline, with real-time stereo and RDS over USB. | [Universal16v2](CB_FM_STEREO-Universal16v2.html) |
| One ESP32-C5 | [C5 V4](ESP32C5v4/README.md) | PDM16 and frequency-specific stereo calibration. The C5 led the paired WEMOS v2 receive test on 1 kHz SINAD and RDS recovery. | [Universal16v2](CB_FM_STEREO-Universal16v2.html) |
| One ESP32-C6 | [C6 V4](ESP32C6v4/README.md) | PDM10 and frequency-specific stereo calibration. The V4 notes give both the separation gains and the RDS results. | [Universal16v2](CB_FM_STEREO-Universal16v2.html) |

Use a browser with Web Serial support and select the controller or single board at **1,500,000 baud**. The COM labels below are examples from the test bench. Move **Stereo Blend** toward Mono for less hiss on a weak signal, or toward Stereo for wider separation. The **75 µs de-emphasis** setting can be switched back on.

## Connect two WEMOS D1 minis

| Firmware pair | Controller and browser port | Radio |
| --- | --- | --- |
| SPI v2 · RAW320 RX3 | **COM28** | **COM27** |
| SPI v1.1 | **COM27** | **COM28** |

| Signal | Controller | Radio | Direction |
| --- | --- | --- | --- |
| SCK | D5 / GPIO14 | D5 / GPIO14 | Controller → radio |
| MOSI | D7 / GPIO13 | D7 / GPIO13 | Controller → radio |
| MISO | D6 / GPIO12 | D6 / GPIO12 | Radio → controller |
| CS | **D1 / GPIO5** | **D8 / GPIO15** | Controller → radio |
| Ground | G / GND | G / GND | Common |

Use 3.3 V SPI logic, short wires, and a shared ground. Keep the radio's D8 low during reset. To reproduce the bench setup, power the boards through separate USB cables and leave their 5 V pins unjoined. If using the optional 5 V jumper, unplug the radio USB and check that the controller's USB source can supply both boards. Select **HQ** in Universal16v6 to reproduce the SPI v2 receive settings. The [SPI v2 README](WEMOS-STEREO-PDM18-SPIv2/README.md) gives the build settings, figures and measurements.

## Later local builds

These projects have separate local firmware packages. Their source folders are outside the supplied V16 snapshot.

| Build | Status and advantage | Host |
| --- | --- | --- |
| **ESP32 Classic V5** | Local TX speaker-monitor release. A MAX98357A plays the right channel during TX. USB still carries RX. V5 matched V4's digital RF counters on the tested program. Final spectral and speaker measurements are open. | Universal16v2 |
| **ESP32 Classic V6 I²S** | Prototype with TX and RX speaker monitoring. Median RX PCMR SINAD measured 13.54 dB with local RX monitoring disabled and 12.07 dB enabled. | Universal16v2 |
| **DUAL-ESP32v1 PDM36** | Later dual Classic prototype. The second board runs a third-order PDM36 modulator at 4.32 million cells/s. The 45-second run completed with no reported missed cells or SPI errors. | Universal16v6 |
| **DUAL-ESP32v1 PDM80** | Earlier dual Classic prototype at 9.60 million cells/s. The RF level differed between the V4 and PDM80 takes, so the comparison leaves the audio gain from the modulator alone unresolved. | Universal16v6 |
| **Solo WEMOS RAW V4** | Experimental raw-I/Q RX on one D1 mini. Solo V3 kept higher measured SINAD and stereo separation in the same-board test. | Universal16v6 |

For **V5/V6 speaker wiring**, connect GPIO18 to BCLK, GPIO19 to LRCLK/LRC, GPIO23 to DIN, GPIO25 to SD_MODE for the right channel, and GND to GND. The breakout needs its own appropriate VIN supply and the speaker goes across its two speaker terminals. GPIO25 targets about 1.05 V. GPIO26 stays free.

### Connect two Classic ESP32 boards

Both DUAL-ESP32 variants use this wiring. On the bench, **COM27** was the controller and RX board, **COM28** was the TX modulator, and only the controller spoke to Universal16v6.

| Signal | Controller | Modulator | Direction |
| --- | --- | --- | --- |
| SCK | GPIO18 | GPIO18 | Controller → modulator |
| MOSI | GPIO23 | GPIO23 | Controller → modulator |
| MISO | GPIO19 | GPIO19 | Modulator → controller |
| CS | GPIO5 | GPIO5 | Controller → modulator |
| READY | GPIO21 | GPIO21 | Modulator → controller |
| Ground | GND | GND | Common |

Use SPI mode 3 at 4 MHz, short 3.3 V signal wires, separate USB power and a common ground. Leave the power pins unjoined. Load both firmwares from the same PDM36 or PDM80 package.

## Documentation checks

- The Classic and C6 illustrations label RF output **76–108 MHz**. The documented V16 tests use a carrier near **2.442 GHz**. The 2.16 MHz figure for Classic is its internal PDM18 cell rate.
- SPI v2's paired RX test showed **47.5 dB** stereo separation on the WEMOS duo and **31.1 dB** on the C5 at VGA 24. The C5 gave **28.6 dB** 1 kHz SINAD averaged across left and right versus **19.0 dB** on the duo, and recovered more RDS groups at both tested gains. The gold-medal figure below describes an earlier **TX** comparison.
- The tuned ESP32 V4 stereo profiles apply around **2,442.3125 MHz**. Read each project's RDS observations alongside its separation figures.
- The supplied snapshot has the firmware sources. Several older README flash commands refer to separately distributed binaries and checksums. Build and upload the named sketches if those matching release files are unavailable.
- The [V15-derived legacy ESP8266 build](CB_FM_STEREO_MPXRX_PCM12TX_ESP8266v2/README.md) uses **±50 kHz** deviation. The ESP32 V3 full-PDM design notes describe the separate **±58.594 kHz** profile. [Classic V3](ESP32v3/README.md) · [C5 V3](ESP32C5v3/README.md) · [C6 V3](ESP32C6v3/README.md)

The earlier [Universal16v1 page](CB_FM_STEREO-Universal16v1.html) and the [closed-circuit demonstration](crypt.mp4) are historical material. See the [repository license](../../LICENSE).

## Notes originales de l’auteur

Les commentaires et illustrations d’origine suivent intégralement. Les précisions ci-dessus donnent le contexte des mesures et des anciennes instructions.

*** PROBLÈME CORRIGÉ SUR LA RÉCEPTION AVEC 2 ESP8266 EN SPI... ON A UNE QUALITÉ DE RÉCEPTION POTABLE COMME LES ESP32 (WEMOS-STEREO-PDM18-SPIv2)

<img width="1024" height="1536" alt="Image ChatGPT 11 déc  2026, 16_21_14" src="https://github.com/user-attachments/assets/fe9b8aa4-5736-4dfa-bf98-504f9c4dceff" />

"crypt.mp4....  exemple de cryptage analogique réussi de mon côté en circuit fermé. MAIS JE NE VOUS DONNERAI PAS LA RECETTE. On a pas le droit en radioamateur"

"On approche de la perfection :P" 

"On peut imaginer pluguer un micro - haut parleur en i2s et se passer du HTML.... À SUIVRE"

"On peut imaginer connecter un buzzer sur une GPIO directement et avoir un PDM 1 bit et écouter la musique réellement envoyée/recue dans le ESP."

You can re-enable the 75 µs de-emphasis whenever you want. (You have almost all the settings at your fingertips.)

<img width="704" height="761" alt="Capture d’écran 2026-12-05 190502" src="https://github.com/user-attachments/assets/6f8e4d88-0b17-41fe-8844-6a7b5989dd6a" />
<img width="1024" height="1536" alt="Image ChatGPT 4 déc  2026, 15_34_28" src="https://github.com/user-attachments/assets/2abd5288-7ee8-4732-b38b-6ab32441bccd" />
"Ne sous-estimez jamais le pouvoir de l'analogique. On baisse la qualité de l'analogique pour nous faire passer a une autre technologie :P (ça s'est déjà vu)"


Move toward Mono to reduce hiss on weak signals. Move toward Stereo for wider stereo separation.

<img width="1099" height="184" alt="Capture d’écran 2026-11-29 083406" src="https://github.com/user-attachments/assets/f9d1ade6-094c-4b9d-bf8c-9dfb3aa4efc0" />

> [!NOTE]
> It has come to my attention that numerous websites now depend upon version V15 of my project. To safeguard against the loss or alteration of files, I shall leave V15 untouched and begin work on a new version: V16. In doing so, I remain free to experiment and tinker as I please, and no existing reference will be broken. The discovery of future versions, I leave to you.
>
> <img width="815" height="590" alt="Capture d’écran 2026-11-29 092921" src="https://github.com/user-attachments/assets/d81925b4-db9f-42a5-a790-77d507bb57f4" />

"The project is getting mature in terms of audio quality, and I'm refining the details. Now let's put the cherry on top."


🍒ESP32 have better quality in TX (FULL PDM 18 on V3) ----> WINNER for the moment

🍒ESP32c5 have better quality in TX (FULL PDM 16 on V3)

🍒ESP32c6 have better quality in TX (FULL PDM 10 on V3)

🍒ESP8266 "Chéri(cherry) j'ai overclocké la cerise à 320mhz o_O " (FULL PDM Experimental)
On manquait de jus donc j'ai squizzé la cerise -_-
L'ESP - 82 - 60 - C6 sonne un peu plus comme le ESP32-C6.... avec ce hack
En tout cas.... la cerise a sonne bien en t________k :P 

"tout ça est parti d'une idée cet été... au mois de juillet... je me disais que ces ESP là sont "sous-estimés" ya moyen de faire de quoi avec ça... de là le reverse-engineering et maintenant la radio... " 
je me demande même qui a eu l'idée en premier... moi ? ou j'ai inspiré d'autres gens à le faire pour le ESP32 ? En tout cas... le esp8266 c moi qui l'a fait.

"Conduire une IA c'Est comme conduire une voiture. Ta beau avoir une Ferrari; si tu ne sais pas conduire; alors tu ponderas pas de projets exceptionnels. Je savais déjà très bien coder d'avance... 
Donne moi une IA et c'est majeur..."

| Processeur | Modulation | Cadence PDM | Pas NCO natif | Résolution dithering |
|---|---|---|---|---|
| **ESP32 Dual-Core** | FULL PDM18 | 2,16 MHz | 39,0625 kHz | **2,170 kHz** |
| **ESP32-C5** | FULL PDM16 | 1,92 MHz | 39,0625 kHz | **2,441 kHz** |
| **ESP32-C6** | FULL PDM10 | 1,20 MHz | 39,0625 kHz | **3,906 kHz** |

It's absolutely insane to push the ESP32 this far! One 240 MHz core handles the entire stereo DSP pipeline, while the other is fully dedicated to precision NCO switching using full 18-cell PDM at 2.16 MHz. All on a single ESP32 chip!

