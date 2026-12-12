*** La réception sur ESP8266 reste encore à corriger... Pour le moment FM MONO est un compromis... Cependant l'émission FM STEREO est très correcte.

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

