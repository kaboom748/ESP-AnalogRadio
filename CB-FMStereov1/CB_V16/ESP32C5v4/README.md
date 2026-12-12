# CB FM Stereo V16 on ESP32-C5 V4

This firmware derives from [ESP32C5v3](../ESP32C5v3/README.md) in `kaboom748/ESP-AnalogRadio` at commit `441209203011abb824e020dcdf3a6a7ef7cb5412`.

## Build and connect

Open [ESP32C5v4.ino](ESP32C5v4.ino) in Arduino IDE with **ESP32C5 Dev Module**, Arduino-ESP32 **3.3.12**, a **240 MHz** CPU, **DIO at 80 MHz**, **8 MB** flash, the `default_8MB` partition layout and PSRAM disabled. Use [Universal16v2](../CB_FM_STEREO-Universal16v2.html) over UART0 at **1,500,000 bit/s**. The bench used a CP210x USB-to-UART bridge.

This checkout ships the source. The earlier release instructions refer to `ESP32C5v4-app.bin` at `0x10000` for a board with compatible V16 bootloader and partitions and `ESP32C5v4-merged.bin` at `0x0` for a complete installation. The merged image includes the bootloader and partition table. The original release instructions listed checksums in `firmware/SHA256SUMS.txt`. Use Arduino IDE to build and upload the source here.

## Stereo compensation

- `C5_V4_TX_COMPENSATION` corrects L−R gain and phase in the coprocessor's PCM12 multiplex. Set the Q14 I and Q coefficients with `C5_V4_TX_COMP_I_Q14` and `C5_V4_TX_COMP_Q_Q14` and the exact calibration frequency with `C5_V4_TX_COMP_FREQUENCY_HZ`. The PDM16 path uses the corrected table at that frequency.
- `C5_V4_RX_COMPENSATION` enables a three-tap Q10 filter on L−R at 40 kS/s. The settings are `C5_V4_RX_TAP_NEW_Q10`, `C5_V4_RX_TAP_CENTER_Q10`, `C5_V4_RX_TAP_OLD_Q10`, `C5_V4_RX_HQ_ONLY`, `C5_V4_RX_CAL_CARRIER_HZ` and `C5_V4_RX_CAL_WINDOW_HZ`. The filter delays L+R by one sample to match L−R. RDS is tapped upstream.

[build_opt.h](build_opt.h) enables both corrections by default. Each option can be set independently with `-D…=1` or `-D…=0`. V16 RF settings and serial formats remain compatible with V3.

The source uses the second combined profile tested, with TX Q14 I/Q coefficients **16912 / 737** and RX Q10 taps **23 / 1091 / 14**. TX compensation applies at **2,442.3125 MHz**. RX compensation applies in HQ mode within ±1 kHz of the same carrier. V4 uses the V3 path outside these conditions.

At nominal level, median separation increased from 31.67 to 41.83 dB in TX on the HackRF Pro and from 24.63 to 33.29 dB in RX on the C5. A separate C6 receiver recovered 24 groups from V4 versus 43 to 46 from V3 in the nominal RDS-only TX test, with incomplete RadioText in the V4 capture. On the C5 RX side, the combined profile recovered 49 groups under audio versus 37 to 40 with V3, and 41 in RDS-only mode versus 46 to 52 with V3. All three fields were complete in the C5 RDS-only V4 capture.

## Why the V3-derived transmitter uses ±58.594 kHz deviation

These implementations use two numerically controlled oscillators (NCOs) to produce identical RF carriers. The carriers combine constructively when they stay phase coherent and switch frequencies together.

In the original firmware, changing frequency could require three RF register writes.

- A common write sets the fractional bits of both NCOs.
- Separate writes set the coarse bits of NCO 1 and NCO 2.

Consecutive inline assembly writes still introduce a timing difference. At high PDM rates, this can cause phase errors, destructive interference, amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="ESP32-C5 FM deviation and NCO timing diagram" src="https://github.com/user-attachments/assets/4f9a2335-cdd5-4a0a-922b-b7b29d31dcc8" />

The two processing blocks in the illustration are the main CPU and the low-power coprocessor.

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

# CB FM Stereo V16 — ESP32C5v4

Ce firmware dérive du dossier `ESP32C5v3` au commit `441209203011abb824e020dcdf3a6a7ef7cb5412` de `kaboom748/ESP-AnalogRadio`.

## Compilation

Ouvrir `ESP32C5v4.ino` dans Arduino IDE et sélectionner **ESP32C5 Dev Module** (Arduino-ESP32 **3.3.12**), 240 MHz, DIO à 80 MHz, flash 8 Mo, partition `default_8MB`, sans PSRAM. Le programme communique sur UART0 à 1 500 000 bit/s via le CP210x. Utiliser `CB_FM_STEREO-Universal16v2.html` du dépôt d’origine.

Avec cette disposition de flash, `ESP32C5v4-app.bin` s’écrit à `0x10000` sur une carte qui utilise déjà le chargeur et les partitions de la V16. L’image `ESP32C5v4-merged.bin` s’écrit à `0x0` et contient aussi le chargeur et la table de partitions. Les empreintes sont dans `firmware/SHA256SUMS.txt` à la racine de l’archive.

## Corrections stéréo

- `C5_V4_TX_COMPENSATION` active la correction de gain et de phase du canal L−R dans le multiplex PCM12 du coprocesseur. Les coefficients I et Q au format Q14 et la fréquence exacte calibrée se règlent avec `C5_V4_TX_COMP_I_Q14`, `C5_V4_TX_COMP_Q_Q14` et `C5_V4_TX_COMP_FREQUENCY_HZ`. Le trajet PDM16 utilise la table corrigée à cette fréquence.
- `C5_V4_RX_COMPENSATION` active le filtre à trois coefficients Q10 sur L−R à 40 kéch/s. Les paramètres sont `C5_V4_RX_TAP_NEW_Q10`, `C5_V4_RX_TAP_CENTER_Q10`, `C5_V4_RX_TAP_OLD_Q10`, `C5_V4_RX_HQ_ONLY`, `C5_V4_RX_CAL_CARRIER_HZ` et `C5_V4_RX_CAL_WINDOW_HZ`. Le filtre retarde L+R d’un échantillon pour l’aligner avec L−R. Le RDS est prélevé en amont.

`build_opt.h` contient les options de compilation. Chaque option de compensation peut être activée indépendamment avec `-D…=1` ou désactivée avec `-D…=0`. Les réglages RF et les formats série de V16 restent compatibles avec la V3.

Les deux corrections sont activées par défaut dans ce ZIP. Le binaire livré est celui du second profil combiné essayé au banc, avec les coefficients TX I/Q Q14 `16912 / 737` et RX Q10 `23 / 1091 / 14`. Le profil TX s’applique à 2 442,3125 MHz. Le profil RX s’applique en mode HQ avec un accord à ±1 kHz de 2 442,3125 MHz. La V4 utilise le trajet V3 en dehors de ces conditions.

Au niveau nominal, la séparation stéréo médiane de ce profil est passée de 31,67 à 41,83 dB en TX au HackRF Pro et de 24,63 à 33,29 dB en RX sur le C5. En RDS seul au niveau nominal, le C6 a reçu 24 groupes en V4 contre 43 à 46 en V3. Le RadioText était incomplet sur le C6 pendant cette prise. En RX sur le C5, le profil combiné a reçu 49 groupes sous audio contre 37 à 40 en V3, et 41 en RDS seul contre 46 à 52 en V3, avec les trois champs complets.

## Note technique du firmware de base

Why the FM deviation must be reduced from ±75 kHz to ±58.594 kHz
The ESP32 Classic, C5 and C6 use two numerically controlled oscillators (NCOs) to generate two identical RF carriers. To achieve constructive interference and maximize the combined RF amplitude, both carriers must remain phase-coherent and switch frequencies at exactly the same time.

In the original firmware, frequency changes can require three separate RF register writes:
- One common write for the fractional bits of both NCOs.
- One write for the coarse bits of NCO 1.
- One write for the coarse bits of NCO 2.
Even when executed consecutively in inline assembly, these separate writes can introduce a small timing difference between the two NCOs. At high PDM switching rates, this may cause phase errors, destructive interference, RF amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="ee4f7ba3-46c0-41da-b78a-86013a9b8c38" src="https://github.com/user-attachments/assets/4f9a2335-cdd5-4a0a-922b-b7b29d31dcc8" />


</details>
