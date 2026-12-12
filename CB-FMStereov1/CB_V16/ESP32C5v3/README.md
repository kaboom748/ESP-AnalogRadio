# ESP32-C5 V3

This is the historical V3 source and paired-NCO design note. The following describes the FM deviation chosen for the paired-carrier full-PDM profile.

Open [CB_FM_STEREO_PCM12_C5_V48_SYNC_BENCH.ino](CB_FM_STEREO_PCM12_C5_V48_SYNC_BENCH.ino). If Arduino IDE asks for a matching folder name, copy the whole sketch and its supporting files into a folder named after the sketch before opening it.

## V3 full-PDM mode and ±58.594 kHz deviation
The ESP32 Classic, C5 and C6 use two numerically controlled oscillators (NCOs) to generate two identical RF carriers. To achieve constructive interference and maximize the combined RF amplitude, both carriers must remain phase-coherent and switch frequencies at exactly the same time.

In the original firmware, frequency changes can require three separate RF register writes:
- One common write for the fractional bits of both NCOs.
- One write for the coarse bits of NCO 1.
- One write for the coarse bits of NCO 2.
Even when executed consecutively in inline assembly, these separate writes can introduce a small timing difference between the two NCOs. At high PDM switching rates, this may cause phase errors, destructive interference, RF amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="ESP32-C5 historical NCO design illustration" src="https://github.com/user-attachments/assets/4f9a2335-cdd5-4a0a-922b-b7b29d31dcc8" />

The two processing blocks in the illustration are the main CPU and the low-power coprocessor.

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

Why the FM deviation must be reduced from ±75 kHz to ±58.594 kHz
The ESP32 Classic, C5 and C6 use two numerically controlled oscillators (NCOs) to generate two identical RF carriers. To achieve constructive interference and maximize the combined RF amplitude, both carriers must remain phase-coherent and switch frequencies at exactly the same time.

In the original firmware, frequency changes can require three separate RF register writes:
- One common write for the fractional bits of both NCOs.
- One write for the coarse bits of NCO 1.
- One write for the coarse bits of NCO 2.
Even when executed consecutively in inline assembly, these separate writes can introduce a small timing difference between the two NCOs. At high PDM switching rates, this may cause phase errors, destructive interference, RF amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="ee4f7ba3-46c0-41da-b78a-86013a9b8c38" src="https://github.com/user-attachments/assets/4f9a2335-cdd5-4a0a-922b-b7b29d31dcc8" />


</details>
