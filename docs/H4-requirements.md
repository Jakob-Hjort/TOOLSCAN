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
| Tasks og køer | Host, analyse, UART og touch | ToolScan.Scanner.c, touch_test.c | Gentagne cyklusser; forklar ejerskab og kopierede snapshots |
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
