# Legacy ESP8266 V2 · MPX receive and PCM12 transmit

This dual-carrier FM stereo firmware was copied unchanged from V15. It uses **±50 kHz deviation** and expects that deviation for reception. The [Universal16v2 host](../CB_FM_STEREO-Universal16v2.html) supports Stereo Blend for its MPX receive path.

For an ESP32-to-ESP8266 link, the original bench note recommends lowering the ESP32 transmit power if the ESP8266 receiver is overloaded. See the original notes below.

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>

No Change; only copied from V15

CB_FM_STEREO-Universal16v2.html --- stereoblend rx mpx supported

WARNING !!!  ±50 kHz only... don't listen to ±75 kHz with this version.

***Lower RF TX Power on ESP32 (ESP32 TX will be OK on RX from ESP8266)


ESP8266 V2 — Dual-carrier FM stereo at ±50 kHz


</details>
