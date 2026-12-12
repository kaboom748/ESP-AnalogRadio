# Single ESP8266 · PDM13 K2 Experimental V2

The author reports that the tested ESP8266 boards tolerated the gradual transition to the experimental 320 MHz clock. An ESP-01 was also tested, with a heatsink suggested in the original note. The startup and overclocking caveats from [Experimental V1](../ESP8266_PDM13_K2_320MHz_EXPERIMENTALv1/README.md) still apply.

The source entry point is [ESP8266_PDM13_K2_320MHz_EXPERIMENTALv2.ino](ESP8266_PDM13_K2_320MHz_EXPERIMENTALv2.ino). Keep `src` with the sketch.

The author found the RDS data visibly distinct and wondered whether this ESP8266 setup was more precise than ESP32. This was a bench observation. The [later WEMOS SPI v2 comparison](../WEMOS-STEREO-PDM18-SPIv2/README.md#receive-benchmark) measures RDS groups and decoded fields for a different firmware and setup.

The original README calls for reduced ESP32 RF output on the ESP32-to-ESP8266 receive test. It uses the phrase “LOW APWR,” which can be confused with a numerical APWR code. The legacy ESP8266 V2 configuration describes 0 as the strongest and 191 as the weakest. Use the command definition of the transmitting build when reproducing the test.

## Original figures and comments

"Étonnamment, les ESP8266 que jai essayé n'ont aucun problème avec le 320mhz.... il est overclocké graduellement..."  :)

"Les données RDS sont très distinctes... selon moi le ESP8266 est plus précis que les ESP32 !??!!?!??!"

<img width="1138" height="881" alt="Historical RDS bench screenshot from December 5, 2026" src="https://github.com/user-attachments/assets/88d5a818-765c-4874-9856-6e44f67629c6" />

<img width="780" height="905" alt="Historical Experimental V2 illustration" src="https://github.com/user-attachments/assets/ff50a34d-8964-400d-b7b3-95d6845629e2" />

<img width="692" height="325" alt="Historical bench screenshot from December 4, 2026 at 12:12" src="https://github.com/user-attachments/assets/83fe8453-ddc8-471f-bb18-bba63368ee64" />

<img width="844" height="690" alt="Historical bench screenshot from December 4, 2026 at 12:15" src="https://github.com/user-attachments/assets/f20a09af-c158-4981-9d14-19c245b7fc35" />

<img width="1134" height="789" alt="Historical bench screenshot from December 4, 2026 at 12:17" src="https://github.com/user-attachments/assets/6a58568d-ef0b-4207-9892-76c77bceadc5" />

## Notes originales

<details>
<summary>Show the complete original README / Afficher le README d’origine</summary>


"Étonnamment, les ESP8266 que jai essayé n'ont aucun problème avec le 320mhz.... il est overclocké graduellement..."  :)

<img width="1138" height="881" alt="Capture d’écran 2026-12-05 213725" src="https://github.com/user-attachments/assets/88d5a818-765c-4874-9856-6e44f67629c6" />
"Les données RDS sont très distinctes... selon moi le ESP8266 est plus précis que les ESP32 !??!!?!??!"

ESP-01 TESTED also... (heatsink plz...)
 
see notice on V1



<img width="780" height="905" alt="download (2)" src="https://github.com/user-attachments/assets/ff50a34d-8964-400d-b7b3-95d6845629e2" />

<img width="692" height="325" alt="Capture d’écran 2026-12-04 121257" src="https://github.com/user-attachments/assets/83fe8453-ddc8-471f-bb18-bba63368ee64" />
LOW APWR on RX from ESP32 to ESP8266!!! (known issue)

<img width="844" height="690" alt="Capture d’écran 2026-12-04 121544" src="https://github.com/user-attachments/assets/f20a09af-c158-4981-9d14-19c245b7fc35" />
<img width="1134" height="789" alt="Capture d’écran 2026-12-04 121719" src="https://github.com/user-attachments/assets/6a58568d-ef0b-4207-9892-76c77bceadc5" />




</details>
