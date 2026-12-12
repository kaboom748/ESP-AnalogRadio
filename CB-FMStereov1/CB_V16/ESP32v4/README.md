# CB FM Stereo V16 on ESP32 Classic V4

This firmware derives from [ESP32v3](../ESP32v3/README.md) in `kaboom748/ESP-AnalogRadio` at commit `441209203011abb824e020dcdf3a6a7ef7cb5412`.

## Build and connect

Open [ESP32v4.ino](ESP32v4.ino) in Arduino IDE with **ESP32 Dev Module**, Arduino-ESP32 **3.3.12**, a **240 MHz** CPU and the default **4 MB** flash layout. Use [Universal16v2](../CB_FM_STEREO-Universal16v2.html) over UART0 at **1,500,000 bit/s**. UART0 uses GPIO1 (TX) and GPIO3 (RX).

This checkout ships the source. The earlier release instructions refer to `ESP32v4-app.bin` at `0x10000` for a board with compatible V16 bootloader and partitions and `ESP32v4-merged.bin` at `0x0` for a complete installation. The original release also listed SHA-256 sums for those images. Use Arduino IDE to build and upload the source here.

## Stereo compensation

- `E32_V4_TX_COMPENSATION` enables the L−R gain and phase correction on the PCM12 PDM18 path. The firmware loads the Q14 table before TX prefill. Set the coefficients with `E32_V4_TX_COMP_I_Q14` and `E32_V4_TX_COMP_Q_Q14` and the frequency with `E32_V4_TX_COMP_FREQUENCY_HZ`.
- `E32_V4_RX_COMPENSATION` enables a 40 kS/s L−R filter after the RDS tap and before the PCM12 output. The three Q10 coefficients are `E32_V4_RX_TAP_NEW_Q10`, `E32_V4_RX_TAP_CENTER_Q10` and `E32_V4_RX_TAP_OLD_Q10`. L+R is delayed by one sample to align it with L−R. Set the scope with `E32_V4_RX_HQ_ONLY`, `E32_V4_RX_CAL_CARRIER_HZ` and `E32_V4_RX_CAL_WINDOW_HZ`.

[build_opt.h](build_opt.h) enables both corrections by default. They can be set independently. This is the first combined profile tested near **2,442.3125 MHz**. TX Q14 coefficients are **17170 / 246**. RX Q10 taps are **−16 / 1056 / −16** and apply in HQ within ±1 kHz of that carrier.

In the HackRF TX test, median stereo separation increased from 32.95 to 47.54 dB at nominal audio level and from 31.87 to 55.98 dB at high audio level. The nominal RX captures recovered PI, station name and RadioText. At weaker RF levels, V4 missed complete RadioText in two runs where V3 recovered it. The active profile remains experimental against the RDS regression criterion.

## Why the V3-derived transmitter uses ±58.594 kHz deviation

These implementations use two numerically controlled oscillators (NCOs) to produce identical RF carriers. The carriers combine constructively when they stay phase coherent and switch frequencies together.

In the original firmware, changing frequency could require three RF register writes.

- A common write sets the fractional bits of both NCOs.
- Separate writes set the coarse bits of NCO 1 and NCO 2.

Consecutive inline assembly writes still introduce a timing difference. At high PDM rates, this can cause phase errors, destructive interference, amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="ESP32 Classic FM deviation and NCO timing diagram" src="https://github.com/user-attachments/assets/ca4e83f2-05aa-4f44-bd01-9aef1a5e952f" />

The illustration labels its RF output 76–108 MHz. The V16 bench uses a carrier near 2.442 GHz.

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

# CB FM Stereo V16 — ESP32 Classic V4

Cette V4 dérive de `CB-FMStereov1/CB_V16/ESP32v3` du dépôt `kaboom748/ESP-AnalogRadio`, au commit `441209203011abb824e020dcdf3a6a7ef7cb5412`.

## Compilation et flash

Ouvrir `ESP32v4.ino` dans Arduino IDE avec **ESP32 Dev Module**, Arduino-ESP32 **3.3.12**, 240 MHz et la disposition de flash de 4 Mo par défaut. Le firmware utilise UART0 à 1 500 000 bit/s sur GPIO1 et GPIO3. L’interface Web Serial est `CB_FM_STEREO-Universal16v2.html`, dans le dépôt d’origine.

Pour cette disposition, `ESP32v4-app.bin` s’écrit à `0x10000` sur une carte qui utilise déjà le chargeur et les partitions compatibles V16. Pour une installation complète, `ESP32v4-merged.bin` se charge à `0x0`. L’archive contient les empreintes SHA-256 des deux images.

## Corrections stéréo

- `E32_V4_TX_COMPENSATION` active le réglage de gain et de phase de L−R sur le trajet PCM12 PDM18. Le firmware charge la table Q14 avant la prélecture TX. Les coefficients se règlent avec `E32_V4_TX_COMP_I_Q14` et `E32_V4_TX_COMP_Q_Q14`, à la fréquence `E32_V4_TX_COMP_FREQUENCY_HZ`.
- `E32_V4_RX_COMPENSATION` active le filtre L−R à 40 kéch/s après le prélèvement RDS et avant le PCM12. Les coefficients `E32_V4_RX_TAP_NEW_Q10`, `E32_V4_RX_TAP_CENTER_Q10` et `E32_V4_RX_TAP_OLD_Q10` sont en Q10. L+R reçoit un échantillon de retard pour rester aligné. Le périmètre se règle avec `E32_V4_RX_HQ_ONLY`, `E32_V4_RX_CAL_CARRIER_HZ` et `E32_V4_RX_CAL_WINDOW_HZ`.

`build_opt.h` contient les options du binaire livré. Les deux corrections se règlent indépendamment.

Cette archive contient le premier profil combiné essayé, avec les corrections activées par défaut à **2 442,3125 MHz**. Le TX utilise les coefficients Q14 `17170 / 246`. Le RX utilise `−16 / 1056 / −16` en Q10, en mode HQ à ±1 kHz de cette porteuse.

Au HackRF, la séparation stéréo médiane en TX passe de 32,95 à 47,54 dB au niveau nominal et de 31,87 à 55,98 dB à fort niveau audio. En RX, les prises nominales ont récupéré le PI, le nom et le RadioText. À signal RF plus faible, le RadioText complet a manqué dans deux essais V4, alors que la V3 le récupérait. Le profil actif reste un profil d’essai au regard du critère de non-régression RDS.

## Note technique de la V3

Why the FM deviation must be reduced from ±75 kHz to ±58.594 kHz
The ESP32 Classic, C5 and C6 use two numerically controlled oscillators (NCOs) to generate two identical RF carriers. To achieve constructive interference and maximize the combined RF amplitude, both carriers must remain phase-coherent and switch frequencies at exactly the same time.

In the original firmware, frequency changes can require three separate RF register writes:
- One common write for the fractional bits of both NCOs.
- One write for the coarse bits of NCO 1.
- One write for the coarse bits of NCO 2.
Even when executed consecutively in inline assembly, these separate writes can introduce a small timing difference between the two NCOs. At high PDM switching rates, this may cause phase errors, destructive interference, RF amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="5cfc7de4-9f30-4e49-8abd-93fb3c11971c" src="https://github.com/user-attachments/assets/ca4e83f2-05aa-4f44-bd01-9aef1a5e952f" />


</details>
