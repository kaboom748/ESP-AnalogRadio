<img width="3360" height="1890" alt="ESP32-S3-PDM24" src="https://github.com/user-attachments/assets/d8b44f54-a1c3-4e97-b222-e1da29461705" />

# CB FM Stereo V16 pour ESP32-S3 · ESP32S3v1

Version expérimentale 1.1 du 21 décembre 2026, dérivée de [ESP32v4](https://github.com/kaboom748/ESP-AnalogRadio/tree/00c9bdca36af14af8753045bd472b5be542cbd9c/CB-FMStereov1/CB_V16/ESP32v4). Les sources modifiées conservent les mentions des auteurs et la licence GPL. Le fichier LICENSE se trouve à la racine de l’archive.

## Connexion

La carte testée est un ESP32-S3 révision 0.2 avec 16 Mo de flash et 8 Mo de PSRAM. Le pont CH343 est relié à UART0 sur GPIO43 et GPIO44. Ouvrir CB_FM_STEREO-Universal16v14-DEMO.html dans un navigateur compatible Web Serial et sélectionner le pont CH343. Le banc a attribué COM27 à cette carte. Le port USB natif du S3 est distinct.

L’interface Web Serial est la copie originale du dépôt, sans modification. La liaison utilise 1 500 000 bauds, 8N1, avec le protocole CB_FM_STEREO 4. Chaque trame représente 3 ms de son stéréo PCM12. PCMT transporte 108 paires à 36 kHz et PCMR en transporte 120 à 40 kHz. Les commandes de flux et les crédits du HTML sont conservés. Pour les fichiers PCMT, PDM10_END est le nom historique du message de fin reconnu par cette version HTML. S3INFO donne la densité PDM réellement utilisée.

## Compilation

La cible est ESP32S3 Dev Module sous Arduino-ESP32 3.3.12. Les fonctions radio internes dépendent précisément du SDK de cette distribution. Le firmware vérifie cette version à la compilation.

- Choisir 240 MHz, QIO 80 MHz, flash 16 Mo, PSRAM désactivée, USB CDC au démarrage désactivé et tâches Arduino sur le cœur 1.
- Utiliser la disposition de partitions Arduino default de 4 Mo sur cette flash de 16 Mo. Le reste est laissé hors du plan de partitions. Les buffers temps réel résident en mémoire interne.
- Ouvrir ESP32S3v1.ino. Le fichier build_opt.h fait partie du projet.
- Pour reproduire la compilation du banc sous Windows, exécuter build_s3.py avec Python 3 depuis le dossier extrait. Ce script fait appel à la chaîne Xtensa installée dans Arduino15 et crée s3-build. Il ne flashe rien. Les quatre images livrées figurent dans le dossier firmware avec leurs décalages dans flash_args.txt.

## Fonctionnement

Le cœur 0 produit les plans TX et gère le flux série pendant l’émission. Le cœur 1 applique les transitions à échéance absolue en IRAM. Chaque échantillon du multiplex à 120 kHz occupe 2 000 cycles. Les 24 cellules durent 83, 84 puis 83 cycles, huit fois. L’accumulateur de premier ordre pondère chaque décision selon sa durée. Le mot commun modifie simultanément les champs fractionnaires des deux NCO. Le logiciel vérifie les registres, sans pouvoir observer séparément les phases analogiques.

Les filtres FIR stéréo TX et RX utilisent les instructions vectorielles PIE de 128 bits du S3. En réception, le cœur 1 réalise l’acquisition I/Q, la démodulation circulaire et le décodage stéréo. Le cœur 0 est suspendu pendant la boucle critique de réception. L’ULP-FSM traite les statistiques de retard en fin de flux. Les quatre autotests vérifient les FIR TX et RX contre une référence scalaire, les 65 536 valeurs d’entrée du calcul de densité et le programme ULP.

À la fréquence demandée de 2 442 312 500 Hz, le réglage TX du canal de différence L−R utilise un facteur Q14 de 17 753, sans correction de phase. Il est propre au banc et ne s’applique pas aux autres fréquences. Le synthétiseur S3 arrondit au kHz. Les unités APWR restent expérimentales et ne donnent pas une puissance en dBm. Le test sur l’air a utilisé APWR 191, atténuation maximale du profil. Aucun flux radio ne démarre au redémarrage.

## Diagnostics

Fermer le port du navigateur avant les essais. Avec Python 3 et pyserial, lancer test_s3.py en précisant le mode et le port. Les tests exigent STATUS et S3INFO du firmware cible. Ils ne commandent aucune émission active.

- `python test_s3.py dry --port COM27` traite des tonalités synthétiques en mémoire.
- `python test_s3.py reg --port COM27` accède au registre commun des deux NCO avec les portes et l’horloge TX coupées.
- `python test_s3.py rx --port COM27 --profile HQ` vérifie les trames de réception. Les autres profils sont ROBUST et MONO.

En dehors du navigateur, STATUS, S3INFO, CAPS, CAPABILITIES?, DIAG et STOP sont des commandes ASCII terminées par un saut de ligne. STOP ramène la carte au repos. Les compteurs ULP cumulent les sessions depuis le démarrage. Le champ dry du diagnostic désigne le dernier trajet TX utilisé. La valeur 0 indique le trajet radio normal, 1 la mémoire et 2 le registre avec TX coupé.

## Limites du prototype

La boucle temps réel hérite du principe de la V4. Elle suspend les interruptions pendant le flux et le firmware désactive les watchdogs de tâche et d’interruption. Ne pas cumuler ce firmware avec des services Wi-Fi, Bluetooth ou USB concurrents. Les tests ne qualifient ni une utilisation continue ni une puissance absolue. Le mode de diagnostic RAWADC du classique reste indisponible. La récupération complète des messages RDS et la qualité sur d’autres porteuses restent à caractériser. Les résultats et la méthode de mesure accompagnent les sources.

