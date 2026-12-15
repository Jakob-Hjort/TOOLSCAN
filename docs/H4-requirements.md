# H4-kravmatrix

## Kildegrundlag

Repositoryets `docs/` indeholder `ble-scanner.md`, `rssi-analysis.md` og
`touchdisplay.md`. Ingen oprindelig læreropgave eller særskilt kravspecifikation
blev fundet ved gennemgangen. Nedenstående emner kommer fra brugerens opgave
og den eksisterende dokumentation; de er ikke verificerede lærerkrav.
Der kan derfor ikke konkluderes, at lærerens fulde opgave er opfyldt.

| Oplyst emne | Implementering / status | Filer | Test og rapportforklaring |
| --- | --- | --- | --- |
| C og embedded hardware | ESP-IDF 5.5.6, ESP32, hardwaretestet ST7789 | firmwareprojektets main/ | Build og dokumenterede fysiske forsøg; forklar hardware/software-grænser |
| GPIO og SPI | LCD SPI2, touch SPI3 | display_config.h, display_test.c, touch_config.h, touch_test.c | LCD fysisk verificeret af brugeren; touch kræver fysisk test |
| UART | Diagnostik og start med s | ToolScan.Scanner.c | Monitor; forklar asynkront input og særskilt output-task |
| BLE-callback | Kopierer målinger til kø | ToolScan.Scanner.c | Hardwareafprøvet BLE; callback er taskkode, ikke ISR |
| ISR | LCD-transfer-callback giver semaphore med FromISR-API | display_test.c | Kodegennemgang; ingen selvstændig GPIO-ISR er implementeret |
| Tasks og køer | NimBLE-host, analyse, UART-output, UART-input, GUI og touch | ToolScan.Scanner.c, touch_test.c, toolscan_ui.c | Gentagne cyklusser; forklar ejerskab og kopierede snapshots |
| State machine | Baseline, nærhed, resultater og fejl | scan_state.c/.h | Hosttests af faser, stopbekræftelse og genstart |
| Ringbuffer og median | 50 poster, 10 målinger pr. post | rssi_analyzer.c/.h | Automatiske beregningstests; forklar filtrering og usikkerhed |
| Headerfiler og konstanter | Adskilte parametre og interfaces | rssi_config.h, display_config.h, touch_config.h, toolscan.h | Build og parameterændringer; undgå magic numbers |
| Hukommelse | Bounded tabeller og genbrug af køer/tasks | scan_state.c, ToolScan.Scanner.c | 10.000 hostcyklusser; fysisk heap-langtidstest er særskilt |
| Persistent NVS | Kun radioopstart er implementeret | ToolScan.Scanner.c | Holdbar registreringskø og strømafbrydelsestests mangler |
| Dataflow / arkitektur | DFD og modulansvar dokumenteret | rssi-analysis.md | Sammenhold diagram med kildekode |
| Wi-Fi, MQTT og katalog | Ikke implementeret i nuværende firmware | Ingen implementering endnu | Integration og end-to-end-tests mangler |
| Selvstændig hardwareinterrupt | Kan ikke verificeres som lærerkrav | Ingen oprindelig læreropgave fundet | Tilføj ikke en kunstig ISR alene til rapporten |

## Manglende eksterne kontrakter

Den eksisterende C#-applikation har GET `/api/health` og POST `/api/tools`.
Der findes ikke GET `/api/manufacturers`, GET
`/api/manufacturers/{id}/series` eller GET `/api/series/{id}/models` i den
undersøgte `server/ToolScan.Api/Program.cs`. MQTT-subscriber og en
SQLite-commitkvittering er heller ikke implementeret der.

Disse mangler skal dokumenteres som integrationer, der endnu ikke er testet.
En MQTT-PUBACK må ikke bruges som bevis for SQLite-lagring. Ingen opdigtede
katalogposter må præsenteres som data hentet fra databasen.

## Enkelhedsgennemgang, 13. december 2026

Oprindelige lærerkrav er fortsat ikke verificeret. Gennemgangen fandt kun
projektets README, udviklingsdokumentation og denne kravmatrix, ikke lærerens
opgave som PDF, Word-fil eller særskilt tekst. Minimumsantal interrupts/tasks,
eventuelle krav om direkte registerstyring, selvstændig hardware-ISR og den
præcise bedømmelse af NVS/netværk kan derfor ikke bekræftes. Punkterne ovenfor
er relevante emner fra brugerens specifikation, ikke dokumentation for
lærergodkendelse.

### Nødvendigt

- `rssi_analyzer.c` og `scan_state.c` er genbrugt uden algoritmeændringer.
  Fast enhedstabel, ringbuffer, median og eksplicitte faser er direkte knyttet
  til identifikation af et værktøj. De eksisterende hosttests skal bevares;
  de linkes ikke ind i ESP32-applikationen.
- Seks relevante tasks findes inklusive NimBLE-host-tasken. Applikationen
  opretter fem: analyse, UART-output, UART-input, GUI og touch. UART-output er
  adskilt, så langsom logning ikke standser analysen; input er adskilt, så
  printkald ikke forsinker s. Touchpolling holdes uden for LVGL-konteksten.
  Ingen task oprettes pr. målecyklus. SDK'et har yderligere interne systemtasks.
- Tre applikationsdatakøer: 32 BLE-observationer, seneste UART-oversigt og
  seneste GUI-snapshot. To outputkøer er nødvendige, fordi en FreeRTOS-kø ikke
  broadcaster en meddelelse til to læsere. Startkommandoen bruger en task-
  notifikation. Displayets completion-semaphore beskytter DMA-bufferen;
  NimBLEs eventkø og timer serialiserer radiostart/stop.
- Seks C-moduler er rimelige: applikationsintegration, RSSI, state machine,
  display, touch og GUI. Ingen ny service-/frameworkopdeling er nødvendig.
  Historiske filnavne `display_test` og `touch_test` dækker nu også aktive
  drivere og er derfor ikke i sig selv grund til sletning.
- LVGL administreres af ESP-IDF Component Manager med manifest og lockfil.
  IDF er præciseret til 5.5.6 og LVGL til 8.4.0. `managed_components/` er en
  genereret mappe og ignoreres af Git. De 1.218 tidligere indekserede LVGL-filer
  er fjernet fra Git-indekset, men ikke fra den lokale disk. Denne ændring er
  staged af `git rm --cached`; der er ikke oprettet et commit. Manifest,
  lockfil, sdkconfig, defaults og egen kode skal fortsat versionsstyres.
  En ny checkout kræver registry-adgang eller en eksisterende component-cache.

### Relevant for de oplyste H4-emner

GAP-callbacken kører i NimBLE-host-tasken og er ikke en ISR. Den kopierer data
til en kø uden at vente. LCD-færdigcallbacken kaldes derimod fra SPI-driverens
interruptkontekst, giver en semaphore med `xSemaphoreGiveFromISR()` og returnerer
oplysning om nødvendigt taskskift. Der er ikke skrevet en selvstændig hardware-
ISR. Touch IRQ er et pollet input; navnet IRQ betyder ikke, at applikationen
installerer en interrupt-handler. Ingen ekstra interrupt er tilføjet for at
opfylde et ubekræftet lærerkrav.

GUI-tasken alene kalder LVGL; touchposition beskyttes af en kort critical
section, og analysedata kopieres gennem kø. Det kan forklares med dataejerskab
og producent/forbruger, uden avancerede designmønstre. Start/stop-bekræftelse,
datatabstællere og fejlbehandling er nødvendige til robust drift, ikke pynt.

### Eventuelt overflødigt og udført oprydning

- RGB-felterne ved hver opstart var en engangshardwaretest. De er fjernet fra
  normal firmware, fordi LVGL selv tegner forsiden. Displayinitialisering,
  DMA-linje, panelhandle og completion-semaphore er bevaret til faktisk GUI-brug.
  Displayets farveorden, SPI-konfiguration og rotation er ikke ændret.
- Rå touchkoordinater er ændret fra INFO til DEBUG. Mapping, filtrering og
  press/release er nødvendige og bevaret. Diagnostikken kan aktiveres ved
  kalibrering uden at fylde normal UART med koordinatlinjer.
- Heapmålinger og afsluttende integritetskontrol er bevaret, fordi gentagne
  cyklusser og begrænset RAM stadig skal valideres på hardwaren. De er relevante
  udviklingsdiagnostikker; efter en dokumenteret langtidstest kan de eventuelt
  gøres konfigurerbare. Samme vurdering gælder gentagen IDLE-status i UART.
- Deaktiverede katalog-/registrerings-/synkroniseringsvisninger er beholdt,
  fordi brugeren specifikt ønskede den visuelle GUI. De er pladsholdere,
  ikke implementeret Wi-Fi, MQTT, katalog, kø eller lagring. Firmwaren må derfor
  ikke beskrives som en færdig registrerings- og netværksløsning i rapporten.

### Verifikation og grænser

Build kontrolleres med `idf.py build`, med komponenter fra manifest/lockfil.
CTest kontrollerer 16 RSSI/state-testgrupper inklusive 10.000 fulde cyklusser
med 50 enheder. Det verificerer ikke GUI-navigation, touchkalibrering,
controllerens signaler, kuldeopstart eller driverheap på ESP32. Disse kræver
separate fysiske tests. Der er ikke flashet i denne gennemgang.

Resultat 13. december 2026: `idf.py build` gennemført med exitkode 0; appstørrelse
`0xad850` bytes og 32 % fri app-partition. LVGL 8.4.0 blev verificeret gennem
Component Manager; registry-opslaget krævede godkendt netværksadgang uden for
sandboxen. CTest bestod, 1/1 testprogram med alle 16 testgrupper.
