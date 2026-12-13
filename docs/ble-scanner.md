# Minimal BLE-scanner – første prototype

Dette dokument beskriver den første scannerfase. Den aktuelle firmware er siden
udvidet med RSSI-analyse og oversigtsvisning; se [RSSI-analyse](rssi-analysis.md)
for den gældende funktion, tests og hardwarevejledning.

## Omfang og struktur

Firmware ligger i `firmware/ToolScan.Scanner` og bruger ESP-IDF v5.5.6 med
target `esp32`. Serveren i `server/ToolScan.Api` er et .NET 10 Minimal API med
EF Core, SQLite, migrationer og endpoints til health og oprettelse af værktøj.
`simulator/` og `tests/` indeholdt ved gennemgangen kun pladsholdere.
Serverkoden er ikke ændret i denne fase.

Scanneren bruger NimBLE i observer-rollen og starter efter synkronisering af
Bluetooth-stakken. Den scanner passivt uden at forbinde til enheder. Intervallet
er 100 ms med et modtagevindue på 50 ms. Dubletfiltrering er deaktiveret, så
samme adresse kan levere flere RSSI-målinger. Der er endnu ingen medianfiltrering,
kandidatudvælgelse eller registrering af værktøj.

Central-rollen er også aktiveret i buildkonfigurationen: ESP32-porten i denne
IDF-version tvinger host-baseret privacy til, som refererer til kryptokode, der
kun bygges med en forbindelsesrolle. Ren observer-konfiguration gav derfor
linkfejlen `undefined reference to ble_sm_alg_encrypt`. Applikationen kalder
ingen forbindelsesfunktioner. SDK-koden er ikke ændret.

GAP-callbacken kopierer adresse, adressetype og RSSI til en FreeRTOS-kø med 32
pladser uden at vente. En separat task viser observationerne på serielporten.
Ved overbelastning kasseres observationer, og antallet logges. RSSI-værdien 127
betyder utilgængelig og vises ikke som en måling. En afsluttet scanning eller en
startfejl medfører et nyt forsøg efter ét sekund via NimBLE-eventkøen.
Efter et host-reset venter scanneren på ny synkronisering.

NVS initialiseres til radiokalibrering. Ved NVS-fejl stopper opstarten med en
fejlmeddelelse; partitionen slettes aldrig automatisk. Køen er kun i RAM og er
ikke den fremtidige holdbare kø til registreringer.

## Build og afprøvning

Åbn en ESP-IDF v5.5.6-terminal, og kør fra projektroden:

```powershell
cd firmware/ToolScan.Scanner
idf.py build
```

`sdkconfig` aktiverer Bluetooth og NimBLE. `sdkconfig.defaults` fastholder de
ønskede scannerindstillinger ved en ny konfiguration. Eksisterende flashmode
(DIO), flashfrekvens (40 MHz), konfigureret flashstørrelse (2 MB) og partitionstabel
er bevaret. Flashstørrelsen er en buildindstilling, ikke en måling af hardwaren.

Når firmware skal prøves på kortet:

```powershell
idf.py -p COM4 flash monitor
```

Afslut monitoren med Ctrl+]. Forvent eksempelvis følgende format (illustrativt):

```text
I (...) TOOLSCAN: Passive BLE scan started (interval=100 ms, window=50 ms)
I (...) TOOLSCAN: BLE AA:BB:CC:DD:EE:FF type=1 RSSI=-63 dBm
```

Adressetyperne fra NimBLE er 0 = public, 1 = random, 2 = public identity og
3 = random identity. Scanneren resolver ikke private adresser og sammenkæder
ikke skiftende adresser til samme fysiske værktøj. RSSI kan ikke garantere
identifikation; senere registrering skal kræve brugerens bekræftelse.

Hardwaretest skal kontrollere, at en kendt BLE-annonsør ses gentagne gange,
at adressen svarer til en uafhængig BLE-scanner (ved samme adresseringsperiode),
og at der kommer nye målinger, når afstanden ændres. Kontroller også scanning
efter genstart og eventuelle kø-overløb i et travlt radiomiljø. Et succesfuldt
build dokumenterer ikke disse hardwareegenskaber.

## Verificeret buildresultat, 12. december 2026

`idf.py build` gennemførte med exitkode 0 under ESP-IDF v5.5.6 til `esp32`.
`build/ToolScan.Scanner.bin` er 465.616 bytes (`0x71ad0`); app-partitionen
på 1 MiB har 56 % ledig plads. Der var ingen compiler- eller linkerfejl efter
rettelsen af NimBLE-rollerne. Buildloggen ligger i `build/ble-build.log`.

PowerShell blokerede indlæsning af installationsprofilen med sin execution policy.
Buildet blev derfor kørt med installationens Python og eksplicitte IDF-/PATH-
miljøvariabler uden ændring af execution policy. Første konfiguration manglede
også `ESP_ROM_ELF_DIR`; den blev angivet i det afsluttende build. Git gav stadig
ejerskabsdiagnostik for SDK og OpenThread under sandbox-brugeren. Det forhindrede
ikke buildet; der blev ikke ændret globale Git-indstillinger.

Firmware er ikke flashet, og scanning på fysisk hardware er ikke verificeret.

## Automatisk flashing – foreløbig vurdering

Projektet bruger allerede `CONFIG_ESPTOOLPY_BEFORE="default_reset"` og
`CONFIG_ESPTOOLPY_AFTER="hard_reset"`. Automatisk reset er således valgt.
Ifølge [Espressifs bootmode-dokumentation](https://docs.espressif.com/projects/esptool/en/latest/esp32/advanced-topics/boot-mode-selection.html)
kræver automatisk download, at USB-UART-adapterens DTR/RTS gennem kortets
resetkredsløb kan styre GPIO0 og EN. Oplysningen »CH340« alene bekræfter ikke,
at de nødvendige signaler er ført korrekt på netop denne kortvariant.

[Espressifs fejlsøgningsvejledning](https://docs.espressif.com/projects/esptool/en/latest/esp32/troubleshooting.html)
forklarer, at »Wrong boot mode detected« betyder, at chippen svarer, men ikke
er i download mode. At manuel download virker, indsnævrer fejlsøgningen til
automatisk reset/download, herunder portkonflikter, driver, timing og kortets
resetkredsløb; det beviser ikke alene en hardwarefejl. `no_reset` hjælper kun,
når chippen allerede er i download mode.

Den konkrete ESP32-2432S028-variant og dens diagram er endnu ikke verificeret.
Der er derfor ikke valgt display-/touch-GPIO'er eller foretaget hardwareændringer.
Flashing og DTR/RTS-adfærd er ikke afprøvet i denne fase.
