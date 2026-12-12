# ESP32 Classic V3

This is the historical V3 source and paired-NCO design note. The following describes the FM deviation chosen for the paired-carrier full-PDM profile.

Open [ESP32v3.ino](ESP32v3.ino).

## V3 full-PDM mode and ±58.594 kHz deviation
The ESP32 Classic, C5 and C6 use two numerically controlled oscillators (NCOs) to generate two identical RF carriers. To achieve constructive interference and maximize the combined RF amplitude, both carriers must remain phase-coherent and switch frequencies at exactly the same time.

In the original firmware, frequency changes can require three separate RF register writes:
- One common write for the fractional bits of both NCOs.
- One write for the coarse bits of NCO 1.
- One write for the coarse bits of NCO 2.
Even when executed consecutively in inline assembly, these separate writes can introduce a small timing difference between the two NCOs. At high PDM switching rates, this may cause phase errors, destructive interference, RF amplitude fluctuations and unwanted spectral components.

<img width="1672" height="941" alt="ESP32 Classic historical NCO design illustration" src="https://github.com/user-attachments/assets/ca4e83f2-05aa-4f44-bd01-9aef1a5e952f" />

The illustration labels its RF output 76–108 MHz. The V16 bench uses a carrier near 2.442 GHz.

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

<img width="1672" height="941" alt="5cfc7de4-9f30-4e49-8abd-93fb3c11971c" src="https://github.com/user-attachments/assets/ca4e83f2-05aa-4f44-bd01-9aef1a5e952f" />


</details>
