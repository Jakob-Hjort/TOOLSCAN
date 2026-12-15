# Minimal displaytest

## Firmwarefærdiggørelse – 15. december 2026

Wi-Fi-/servermenu, skærmtastatur, API-katalog, MQTT med applikations-ACK og
en persistent registreringskø er nu implementeret. Se
[den aktuelle embedded-beskrivelse og teststatus](EMBEDDED_IMPLEMENTATION.md).
Den beskriver også de nye RAM-/partitionsindstillinger. Afsnittene nedenfor
er historik; deres udsagn om manglende netværksfunktioner og fast LVGL-pulje
beskriver tidligere versioner.

Den afsluttende version er flashet på COM4 med manuel BOOT og uden automatisk
reset. Opstart samt to UART-styrede BLE-forløb er verificeret med 23/20 enheder,
ingen tabte rapporter og heap-integritet OK. Fri RAM under måling er cirka
47–48 kB. Fysisk touch/tastatur og Wi-Fi-menuen kræver stadig afprøvning.

## Aktuel GUI-version – 13. december 2026

Efter enkelhedsgennemgangen tegnes RGB-engangstesten ikke længere ved normal
opstart. Funktionen `toolscan_display_test()` initialiserer alene det vedvarende
displayinterface til GUI'en; navnet er historisk. Rå touchlogning er nu DEBUG
i stedet for INFO. LVGL hentes gennem manifest/lockfil; genererede biblioteks-
filer under `managed_components/` skal ikke versionsstyres. Se også
[H4-kravmatrix og gennemgang](H4-requirements.md).

Buildet er gennemført med ESP-IDF 5.5.6 og LVGL 8.4.0, exitkode 0.
De 16 eksisterende RSSI/state-testgrupper består fortsat. UI, touchklik og kold
opstart af denne nye GUI-version er endnu ikke fysisk verificeret. Automatisk
flash på COM4 fejlede med boot mode 0x13; manuel download mode kræves fortsat.

Den aktuelle firmware viser en LVGL 8.4-forside ved opstart og efter fuld
strømafbrydelse. De nedenstående afsnit om engangstest beskriver tidligere
versioner. Displayets SPI, RGB565-farveorden, inversion og 240x320-rotation er
bevaret; GUI'en bruger den verificerede portrætorientering.

`display_test.c` beholder nu panelhandle, SPI-IO, DMA-linje og completion-
semaphore gennem applikationens levetid. GUI-tasken tegner via
`toolscan_display_write()`. Et fast drawbuffer på otte linjer bruges af LVGL;
der allokeres ingen fuld framebuffer. Farvekonvertering til SPI-wireformat
sker i den eksisterende DMA-linje. Alle LVGL-kald foretages af GUI-tasken.

`toolscan_ui.c/.h` implementerer forside, status under de to scanningsfaser,
scrollbare resultater, kandidatvalg, registreringsformular, registreringsstatus
og indstillinger. Der oprettes højst otte kandidatrækker ad gangen; knappen
FLERE RESULTATER viser resten uden at skabe 50 komplette widgetgrupper i RAM.
Aktuel kandidat gemmes som et indeks i GUI-taskens egen snapshot-kopi.

GUI'en bruger `toolscan_request_scan()` ligesom UART-kommandoen s. Opstart
starter ikke længere automatisk en måling. Resultaterne publiceres efter
bekræftet radiostop. Snapshots kopieres gennem en separat FreeRTOS-kø med
længde 1; GUI'en læser aldrig scannerens mutable enhedstabel direkte.
Touch-tasken afleverer press/release og koordinater gennem en kort critical
section. Sidste koordinat bevares ved release, så knapper ikke mister klik.

Manufacturer, Serie og Model vises som deaktiverede dropdowns med teksten
Afventer databasekatalog. GEM og synkronisering er deaktiveret; GUI'en angiver
klart, at katalog, Wi-Fi/MQTT og holdbar registreringskø ikke er implementeret.
Der vises ingen opdigtede producentdata eller falsk besked om serverlagring.
Dette er en GUI-integration med fungerende scanning, ikke en færdig netværks-
eller registreringsimplementering.

Verificer efter flashing: afbryd strøm i mindst fem sekunder, tilslut igen,
kontroller forsiden, START SCAN, faseinstruktioner, automatisk resultatskift,
valg af kandidat og formular, TILBAGE, NY SCANNING og INDSTILLINGER. Gentag
med s fra UART, hvis touchkalibreringen endnu ikke passer. Sort skærm kan også
skyldes boot/download-mode eller opstartsfejl; den tidligere sorte skærms
præcise årsag er ikke bevist alene ved kodegennemgang.

Afhængigheden er deklareret i `main/idf_component.yml`, og LVGL-konfigurationen
bruger RGB565 uden byteswap og 64 KiB intern LVGL-pulje. SPI-driveren foretager
den nødvendige wire-byteswap. Eksisterende displayfarveindstillinger er uændrede.

## Touchtest med XPT2046

Brugeren har fysisk verificeret ST7789, korrekt farvegengivelse og den
eksisterende grafik. Farveorden, inversion, SPI2-indstillinger og rotation er
derfor bevaret uændret. Touchtesten tegner ikke markeringer: displaytesten
frigiver sine panel-/SPI-handles efter tegningen. Den verificerede testgrafik
bevares i controllerens RAM, og touchdiagnostikken foregår uafhængigt via UART.

Rv3-kortdefinitionen nedenfor angiver XPT2046 og følgende forbindelser:

| Touchsignal | GPIO |
| --- | --- |
| MOSI / DIN | 32 |
| MISO / DOUT | 39 |
| SCLK | 25 |
| CS | 33 |
| PENIRQ, aktiv LOW | 36 |

Der bruges SPI3 mode 0 ved 1 MHz, adskilt fra displayets SPI2 mode 3.
GPIO36 og GPIO39 er input-only og har ingen interne pull-ups. IRQ poll'es;
der installeres ingen touch-ISR. Controller og forbindelser er verificeret mod
[Rv3-definitionen](https://github.com/rzeldent/platformio-espressif32-sunton/blob/main/esp32-2432S028Rv3.json),
men er endnu ikke elektrisk verificeret på brugerens kort. XPT2046-protokollen
er kontrolleret mod [databladet](https://files.waveshare.com/wiki/common/XPT2046_Datasheet.pdf).
En SPI-overførsel, som returnerer uden fejl, beviser ikke, at controlleren svarer.

`touch_test.c` bruger ESP-IDF SPI master i C uden Arduino. X/Y læses med
0xD0/0x90, Z1/Z2 med 0xB0/0xC0; 24 clockpulser giver en 12-bit konvertering.
PD=00 genaktiverer PENIRQ mellem læsningerne. Tre X/Y-par medianfiltreres.
Et tryk kræver aktiv IRQ, gyldige trykværdier og to på hinanden følgende
godkendte polls med 20 ms pause. UART begrænses til cirka én linje pr. 150 ms.
Afbrudte/flydende SPI-linjer med Z-værdier 0 eller 4095 afvises.

Touch-tasken oprettes én gang efter NimBLE-opstart med prioritet 2 og 3072 bytes
stack. Der allokeres ikke hukommelse pr. måling. SPI-fejl logges, og touch-taskens
ressourcer frigives uden at stoppe BLE eller UART-kommandoen `s`.

### Kalibrering og fysisk test

1. Byg med `idf.py build` fra `firmware/ToolScan.Scanner`. Flash manuelt, når
   det ønskes, med `idf.py -p COM4 flash monitor`. Der er ikke flashet automatisk.
2. Bekræft, at den eksisterende RGB-testgrafik er uændret, og at UART viser
   `XPT2046 ready`. Denne linje bekræfter softwareopstart, ikke fysisk touch.
3. Tryk med en plaststylus ved centrum og derefter tæt ved alle fire hjørner.
   Forvent `raw X=... Y=... Z=... -> screen X=... Y=...` kun ved berøring.
   Et elektrisk resistivt panel kan kræve et tydeligere tryk end en telefon.
4. Startværdierne i `touch_config.h` er X/Y=200..3900, uden aksebytning og
   med spejling af X, som Rv3-profilen. De er foreløbige, ikke målt på dette
   kort. Skærmkoordinater er portræt X=0..239 og Y=0..319 og clamps ved kanten.
5. Hvis rå X primært ændres ved lodret bevægelse, aktiveres `TOUCH_SWAP_XY`.
   Juster derefter `TOUCH_MIRROR_X/Y`, så højre/ned giver stigende skærmkoordinat.
   Ændr kun touchheaderen, ikke de fungerende displayindstillinger.
6. Noter rå koordinater ved punkter 10 pixels inden for venstre/højre og
   top/bund. For hver relevant rå akse med observationspar (p1,r1),(p2,r2)
   beregnes hældning k=(r2-r1)/(p2-p1). Rå endepunkter er r0=r1-k*p1 og
   rEnd=r0+k*(N-1), hvor N er 240 eller 320. Sæt MIN til det mindste endepunkt,
   MAX til det største, og spejling efter retningen. Gentag efter et nyt build.
   Hvis akserne er byttet, kalibreres rå Y mod skærm-X og rå X mod skærm-Y.
7. Bekræft hjørner og centrum igen. Nuværende mapping er lineær pr. akse og
   korrigerer ikke mekanisk skævhed; store resterende fejl kræver en senere
   affine kalibrering. Kalibreringen lagres i headeren, ikke i NVS.
8. Kontroller fortsat BLE-måling og `s` gennem flere cyklusser. Hold også fingeren
   stille, slip og tryk igen for at undersøge støj, debouncing og falske tryk.

Ny touchfunktion, mapping og kalibrering er endnu ikke fysisk afprøvet. Der er
ikke ændret ledninger, displaykonfiguration, RSSI-algoritme eller state machine.

## Oprindelig displaytest

Verificeret build: `idf.py build` under ESP-IDF 5.5.6 afsluttede med exitkode 0,
uden compiler- eller linkerfejl. Appen er `0x7dbb0` bytes med 51 % fri app-partition.
Flashargumenterne og `sdkconfig` angiver nu 4 MB. De eksisterende 16 RSSI/state-
testgrupper bestod igen via CTest. Fysisk displayfunktion er endnu ikke testet.

Første profil er ESP32-2432S028Rv3 med ST7789, 240 × 320 i portræt.
Controlleren på det fysiske kort er endnu ikke verificeret. Testen bruger C og
ESP-IDF 5.5.6's indbyggede `esp_lcd` ST7789-driver, uden Arduino eller LVGL.

Pinout og SPI-indstillinger følger den offentlige
[Rv3-kortdefinition](https://github.com/rzeldent/platformio-espressif32-sunton/blob/main/esp32-2432S028Rv3.json).
Den bruges som dokumenteret forsøgsprofil, ikke som bevis for kortets controller.

| Funktion | Konfiguration |
| --- | --- |
| SPI-host | SPI2, DMA automatisk |
| MOSI | GPIO13 |
| Clock | GPIO14 |
| CS | GPIO15 |
| DC | GPIO2 |
| Reset | -1, software-reset |
| MISO | Ikke anvendt; ingen controller-ID-aflæsning |
| Backlight | GPIO21, HIGH tænder |
| SPI | Mode 3, 24 MHz |
| Farveformat | RGB565, MSB først |
| Rotation | Portræt, ingen swap eller spejling |

Alle hardwarevalg ligger i `main/display_config.h`. RGB/BGR, inversion,
spejling og SPI-clock kan justeres her efter den fysiske test. Geometrien i denne
første test er portræt; 90 graders rotation kræver også ombytning af logisk bredde
og højde samt test af koordinaterne.

ST7789-fabrikken vælges med `TOOLSCAN_LCD_NEW_PANEL`. En verificeret ILI9342-
driver med samme `esp_lcd`-panelinterface kan indsættes gennem headerens driver-
adapter og den nødvendige CMake-afhængighed. ILI9342-initsekvens er **ikke**
implementeret eller testet her; vælg ikke blot et andet navn på ST7789-driveren.
BLE-, RSSI- og UART-koden behøver ingen controllerændringer.

Testen tænder backlight og skriver hele skærmen sort med tre felter i midten:
rød til venstre, grøn i midten og blå til højre. Tekst er bevidst udeladt for
at undgå en grafikafhængighed i hardwaretesten. Der bruges én DMA-egnet
scanlinje på 480 bytes og en semaphore til at vente på færdig SPI-overførsel,
før linjen genbruges. Køer, panelhandle og buffer frigives efter tegningen;
controllerens billedhukommelse og backlight bevarer billedet.

Fejl fra displayopstart logges med tagget DISPLAY og er ikke fatale for
scanneropstarten. RSSI-beregninger, NimBLE, køer, state machine og `s` er bevaret.
Flashheaderen er ændret fra 2 MB til de oplyste 4 MB i `sdkconfig` og
`sdkconfig.defaults`. Partitionstabellen er bevaret, så NVS og app-offsets
ikke flyttes; ændringen giver ikke automatisk app-partitionen mere plads.

## Manuel test

1. Byg i ESP-IDF 5.5.6-terminal fra `firmware/ToolScan.Scanner`: `idf.py build`.
2. Flash selv, når du ønsker det: `idf.py -p COM4 flash monitor`.
3. Kontroller backlight, sort baggrund og rækkefølgen rød/grøn/blå.
4. Ved byttet rød/blå prøves BGR i hardwareheaderen; ved negative farver prøves
   inversion. Et sort eller hvidt display beviser ikke alene forkert controller:
   kontroller også UART-fejl, profil og kortmærkning.
5. Kontroller at den almindelige 10+10 sekunders BLE-måling fortsætter, og at
   `s` stadig starter næste måling efter resultatet.

GPIO2 og GPIO15 er boot-strapping-pins på ESP32; der ændres ingen ledninger.
Touchcontrolleren og dens SPI-bus bruges ikke i denne test. Der er ikke flashet
eller udført fysisk displaytest under implementeringen.
