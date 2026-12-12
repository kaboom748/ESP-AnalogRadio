# CB FM Stereo V16 on ESP32-C6 V4

This firmware derives from [ESP32C6v3](../ESP32C6v3/README.md) in `kaboom748/ESP-AnalogRadio` at commit `441209203011abb824e020dcdf3a6a7ef7cb5412`.

## Build and connect

Open [ESP32C6v4.ino](ESP32C6v4.ino) in Arduino IDE with **ESP32C6 Dev Module** (FQBN `esp32:esp32:esp32c6`), Arduino-ESP32 **3.3.12**, a **160 MHz** CPU and the default **4 MB** flash layout. Use [Universal16v2](../CB_FM_STEREO-Universal16v2.html) over UART0 at **1,500,000 bit/s**. The bench used a CH343 USB-to-UART bridge.

This checkout ships the source. The earlier release instructions refer to `ESP32C6v4-app.bin` at `0x10000` for a board with compatible V16 bootloader and partitions and `ESP32C6v4-merged.bin` at `0x0` for a complete installation. The merged image includes the bootloader and partition table. The original release instructions listed checksums in `firmware/SHA256SUMS.txt`. Use Arduino IDE to build and upload the source here.

## Stereo compensation

- `C6_V4_TX_COMPENSATION` enables PCM12 precompensation on the PDM10 path. The Q14 coefficients `C6_V4_TX_COMP_I_Q14` and `C6_V4_TX_COMP_Q_Q14` set L−R gain and phase. The correction applies at `C6_V4_TX_COMP_FREQUENCY_HZ`.
- `C6_V4_RX_COMPENSATION` enables the 40 kS/s L−R filter with Q10 settings `C6_V4_RX_TAP_NEW_Q10`, `C6_V4_RX_TAP_CENTER_Q10` and `C6_V4_RX_TAP_OLD_Q10`. The filter delays L+R by one sample to align it with L−R. The scope is set by `C6_V4_RX_HQ_ONLY`, `C6_V4_RX_CAL_CARRIER_HZ` and `C6_V4_RX_CAL_WINDOW_HZ`.

[build_opt.h](build_opt.h) enables both corrections by default. Both can be configured independently. The PTT button, PCM12 frames and RDS remain available through the V16 protocol. TX Q14 coefficients are **16859 / 66** at **2,442.3125 MHz**. RX Q10 taps are **13 / 1131 / −27** and apply in HQ within ±1 kHz of that carrier.

In the combined-profile bench test, nominal median stereo separation increased from 31.03 to 37.68 dB in TX on the HackRF Pro and from 24.40 to 33.77 dB in RX on the C6 on the first pass. The C6 recovered 44 and 54 valid RDS groups under audio at nominal RF level in two V4 trials, versus 57 and 63 in V3. The original set of bench notes covered field recovery, low-signal and PTT tests.

## Why the V3-derived transmitter uses ±58.594 kHz deviation

These implementations use two numerically controlled oscillators (NCOs) to produce identical RF carriers. The carriers combine constructively when they stay phase coherent and switch frequencies together.

In the original firmware, changing frequency could require three RF register writes.

- A common write sets the fractional bits of both NCOs.
- Separate writes set the coarse bits of NCO 1 and NCO 2.

Consecutive inline assembly writes still introduce a timing difference. At high PDM rates, this can cause phase errors, destructive interference, amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="ESP32-C6 FM deviation and NCO timing diagram" src="https://github.com/user-attachments/assets/d7342c6b-ff7e-403a-bcf4-3ff15e3496fe" />

The illustration labels its RF output 76–108 MHz. The V16 bench uses a carrier near 2.442 GHz.

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

# CB FM Stereo V16 — ESP32C6v4

Cette V4 dérive de `CB-FMStereov1/CB_V16/ESP32C6v3` du dépôt `kaboom748/ESP-AnalogRadio`, au commit `441209203011abb824e020dcdf3a6a7ef7cb5412`.

## Compilation et flash

Ouvrir `ESP32C6v4.ino` dans Arduino IDE, avec **ESP32C6 Dev Module** (FQBN `esp32:esp32:esp32c6`) et Arduino-ESP32 **3.3.12**. Le C6 utilise son horloge à 160 MHz, la disposition de flash de 4 Mo par défaut et UART0 à 1 500 000 bit/s via le CH343 du banc. Utiliser `CB_FM_STEREO-Universal16v2.html` du dépôt d’origine.

Avec cette disposition, `ESP32C6v4-app.bin` s’écrit à `0x10000` sur une carte qui utilise déjà le chargeur et les partitions V16. L’image `ESP32C6v4-merged.bin` s’écrit à `0x0` et comprend le chargeur et la table de partitions. Les empreintes sont dans `firmware/SHA256SUMS.txt`.

## Corrections stéréo

- `C6_V4_TX_COMPENSATION` commande la précompensation PCM12 du trajet PDM10. Le gain et la phase de la voie L−R sont définis par les coefficients Q14 `C6_V4_TX_COMP_I_Q14` et `C6_V4_TX_COMP_Q_Q14`. La correction s’applique à la fréquence indiquée par `C6_V4_TX_COMP_FREQUENCY_HZ`.
- `C6_V4_RX_COMPENSATION` commande le filtre L−R à 40 kéch/s, avec les trois coefficients Q10 `C6_V4_RX_TAP_NEW_Q10`, `C6_V4_RX_TAP_CENTER_Q10` et `C6_V4_RX_TAP_OLD_Q10`. Le filtre aligne L+R par un retard d’un échantillon. Le périmètre est déterminé par `C6_V4_RX_HQ_ONLY`, `C6_V4_RX_CAL_CARRIER_HZ` et `C6_V4_RX_CAL_WINDOW_HZ`.

`build_opt.h` fixe le profil du binaire livré. Les deux corrections se règlent indépendamment. Le bouton PTT, les trames PCM12 et le RDS restent accessibles via le protocole V16.

Les deux corrections sont activées par défaut dans cette archive. Le réglage TX utilise `16859 / 66` en Q14 à 2 442,3125 MHz. Le réglage RX utilise `13 / 1131 / −27` en Q10, en mode HQ avec un accord à ±1 kHz autour de cette fréquence.

Ce profil combiné a été essayé au banc. La séparation stéréo nominale médiane est passée de 31,03 à 37,68 dB en TX au HackRF Pro et de 24,40 à 33,77 dB en RX sur le C6 lors du premier passage. En RX nominal sur le C6, les deux prises V4 ont donné 44 et 54 groupes RDS valides sous audio, contre 57 et 63 dans les prises V3. Le compte rendu détaille la récupération des champs, les niveaux faibles et les essais PTT.

## Note technique du firmware de base

Why the FM deviation must be reduced from ±75 kHz to ±58.594 kHz
The ESP32 Classic, C5 and C6 use two numerically controlled oscillators (NCOs) to generate two identical RF carriers. To achieve constructive interference and maximize the combined RF amplitude, both carriers must remain phase-coherent and switch frequencies at exactly the same time.

In the original firmware, frequency changes can require three separate RF register writes:
- One common write for the fractional bits of both NCOs.
- One write for the coarse bits of NCO 1.
- One write for the coarse bits of NCO 2.
Even when executed consecutively in inline assembly, these separate writes can introduce a small timing difference between the two NCOs. At high PDM switching rates, this may cause phase errors, destructive interference, RF amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="24737e22-a116-415c-98f1-829e74687161" src="https://github.com/user-attachments/assets/d7342c6b-ff7e-403a-bcf4-3ff15e3496fe" />


</details>
