# TOOLSCAN – faktisk embedded-implementering

Teknisk grundlag til Embedded H4-produktrapporten. Opdateret 15. december 2026.
Dokumentet beskriver applikationskoden i `firmware/ToolScan.Scanner`, ESP-IDF
5.5.6, NimBLE og LVGL 8.4.0 til den oprindelige ESP32. Det er ikke en beskrivelse
af ESP32-S3. Displayprofilen er projektets eksisterende ST7789/XPT2046-profil.
Hardwaretest og integrationstest skal læses særskilt fra implementeringsbeskrivelsen.

## 1. Interrupts og callbacks

| Hændelse | Funktion og kildefil | Kontekst og videreføring |
| --- | --- | --- |
| Afsluttet SPI-farveoverførsel til LCD | `transfer_done()` i `main/display_test.c` | Callback i SPI-driverens interruptkontekst. Kalder `xSemaphoreGiveFromISR()` og returnerer, om en højere prioriteret task skal vækkes. GUI-tasken venter på semaforen i `toolscan_display_write()`, før DMA-linjen genbruges. |
| Modtaget BLE-annonce | `gap_event()`, `BLE_GAP_EVENT_DISC`, i `main/ToolScan.Scanner.c` | Almindelig NimBLE-hostcallback, ikke hardware-ISR. Kopierer adresse, type, RSSI, tidspunkt og annoncebytes til `report_queue` med `xQueueSend(..., 0)`. Ved fuld kø tælles tab; callbacken venter ikke. |
| BLE-scan afsluttet/afbrudt | `gap_event()`, `BLE_GAP_EVENT_DISC_COMPLETE` | Atomiske flag opdateres; utilsigtet stop planlægger nyt forsøg via NimBLE-callout. |
| BLE-host synkroniseret eller nulstillet | `on_sync()` / `on_reset()` i samme fil | Hostcallbacks; kalder radiostyringen eller opdaterer atomiske statusflag. |
| Radiokommando og genforsøg | `radio_control()` / `retry_scan()` | NimBLE-eventkø og timer-callout kalder `apply_radio_request()`. Kun hostkonteksten starter/stopper selve discovery-funktionen. |
| Wi-Fi mistet, IP modtaget/mistet, Wi-Fi-scan færdig | `wifi_event()` i `main/toolscan_network.c` | ESP-event-taskcallback, ikke ISR. Atomiske flag læses af `network_task()`. AP-resultater behandles derefter i tasken. |
| MQTT tilsluttet, SUBACK, transportfejl, besked | `mqtt_event()` i samme fil | MQTT-taskcallback. Atomiske flag beskriver broker og abonnement. ACK-fragmenter samles i en afgrænset buffer, valideres i `receive_ack()` og kopieres til `acks`-køen. NVS ændres kun af netværkstasken. |
| LVGL-knap/dropdown/tastatur | Fx `connect_wifi()`, `catalog_selected()`, `save_registration()` i `main/toolscan_ui.c` | Almindelige GUI-taskcallbacks. Afleverer kommandoer med nul ventetid. Netværksarbejde udføres af en anden task. |
| LVGL opdaterer display eller læser touch | `flush()` / `touch_read()` i samme fil | Synkrone LVGL-drivercallbacks. `flush()` bruger det bevarede LCD-interface; `touch_read()` kopierer touchdata under en kort critical section. |

Der er ingen egen `attachInterrupt()`, `gpio_isr_handler_add()` eller touch-ISR.
PENIRQ på GPIO36 **poll'es** i `touch_task()` i `main/touch_test.c`, normalt hver
20 ms. X/Y medianfiltreres over tre målinger, og to gyldige polls kræves før
press. Det er debouncing i en task. Brug af en IRQ-benforbindelse er ikke i sig
selv brug af en interrupt-service-rutine.

SPI-driverens interne ISR er bibliotekskode; applikationens `transfer_done()`
er en callback udført fra denne ISR. I den installerede IDF-kilde går kaldet
via `components/esp_lcd/spi/esp_lcd_panel_io_spi.c`,
`lcd_spi_post_trans_color_cb()`. De øvrige ovenstående callbacks er ikke ISR'er.

## 2. Konkrete tilstandsmaskiner

### BLE-identifikation

`scan_mode_t` i `main/scan_state.h` og funktionerne i `scan_state.c` definerer:

`IDLE → BASELINE_SCANNING → NEAR_SCANNING → PROCESSING → RESULTS`.

`scan_state_start()` starter en frisk 10-sekunders baseline. `scan_state_tick()`
fryser baseline ved deadline og starter 10 sekunders nærhedsmåling. Derefter
rangeres enhederne, og resultaterne fryses. `PROCESSING` er en kort, synkron
beregningstilstand, ikke en ekstra task. `scan_state_observe()` bruger
observationens monotone tidspunkt, så køforsinkelse ikke flytter prøver ind i
en forkert fase. For gamle rapporter tælles som `late_reports`.

Ved fejl under måling bruges `ERROR`. Analyse-tasken beder om radiostop og
starter derefter en helt ny baseline. `scan_state_confirm_stopped()` og
`scan_state_take_results()` sikrer, at frosne resultater først afleveres efter
bekræftet radiostop, én gang pr. måling. En ny scan kræver afsluttet forløb.
UART `s` og GUI-knappen bruger samme `toolscan_request_scan()`.

### Wi-Fi og MQTT

Netværkstilstandene implementeres med flag, tidspunkter og callbacks i
`network_task()`; der findes ikke en separat Wi-Fi-enum:

- Ikke konfigureret: ingen gemt SSID og ingen automatisk forbindelsesstart.
- Forbinder: `begin_connect()` konfigurerer STA og starter et asynkront forsøg.
- Forbundet: `IP_EVENT_STA_GOT_IP` er modtaget. En succesfuld konfiguration kan
  nu gemmes i NVS. Et opkald til `esp_wifi_connect()` alene giver ikke denne status.
- Fejl/genforsøg: IP mangler efter 20 sekunder, eller forbindelsen er mistet.
  Nyt forsøg sker efter 15 sekunder. Brugeren kan vælge et andet netværk.

MQTT starter efter faktisk IP-forbindelse. `MQTT_EVENT_CONNECTED` bekræfter
brokerforbindelsen. Der abonneres med QoS 1 på ACK-topic; først et SUBACK med
accepteret returkode giver `ack_subscribed`. Afvist abonnement, DNS- og
transportfejl vises som fejl. MQTT-klienten genforbinder med 15 sekunders
interval. Wi-Fi-tab destruerer klienten; en ny oprettes ved genforbindelse.

### Registrering og skærmforløb

`show_page()` i `toolscan_ui.c` bruger sider for forside, måling, resultater,
registreringsformular, registreringsstatus, indstillinger, Wi-Fi-liste,
SSID/adgangskode og serverkonfiguration. De er GUI-tilstande, ikke hardware-ISR'er.

Registrering følger:

1. Brugeren vælger en kandidat og Producent → Serie → Model fra API-kataloget.
2. **BEKRÆFT OG GEM** afleverer en kommando. Dette er endnu ikke en gemt registrering.
3. `add_registration()` opretter UUID v4 og skriver hele den opdaterede kø med
   `nvs_set_blob()` og `nvs_commit()`. Først herefter vises **Afventer synkronisering**.
4. `send_pending()` afleverer JSON med QoS 1: **Sendt, afventer kvittering**.
5. `apply_ack()` accepterer `created` eller `already_registered`, med matchende
   `registrationId` og positivt `toolId`: **Registreret**. Den opdaterede kø
   gemmes, før RAM-kopien udskiftes.
6. Timeout eller transportfejl bevarer posten og dens ID. En negativ ACK giver
   **Fejl**, gemmer `rejected` og stopper automatiske genforsøg for den post.
   Andre poster kan fortsat sendes. **GENFORSØG / SYNK** ophæver afvisningen med
   samme registrerings-ID. Afviste poster slettes ikke.

## 3. Headerfiler og konstanter

| Header | Faktisk indhold og formål |
| --- | --- |
| `main/display_config.h` | Verificeret projektprofil for ST7789, SPI2, GPIO13/14/15/2, GPIO21 til backlight, mode 3, 24 MHz og 240×320. Farveorden/rotation er bevaret. |
| `main/touch_config.h` | Separat SPI3 og XPT2046-ben, clock, rå kalibreringsgrænser, aksebytning, spejling og trykgrænse. Kalibreringen er en hardwareindstilling. |
| `main/rssi_config.h` | Maks. 50 enheder, historik 10 prøver, mindst 5 prøver, 10+10 sekunder, friskhedsgrænser, 3 dB minimumstigning og tvetydighedsmargin, 20 dB stabilitetsgrænse, BLE-interval og kølængder. |
| `main/rssi_analyzer.h` | Observationer, enhedstabel, ringbufferfelter, resultattyper og analyse-API. |
| `main/scan_state.h` | Målefaser og regler for tidsforløb, radiostop og resultatlevering. |
| `main/toolscan.h` | Ikke-blokerende `toolscan_request_scan()` til GUI og UART. |
| `main/toolscan_ui.h` | Snapshot-kontrakt mellem analyse-task og GUI; ingen deling af mutable analyseresultater. |
| `main/toolscan_network.h` | Kommando-API, snapshots, maks. 16 AP'er, 24 katalogposter pr. niveau, 12 KiB HTTP-svar og 15-sekunders genforsøgs-/ACK-frister. |
| `main/registration_queue.h` | 12 holdbare køpladser, versionsnummer og registreringsfelter samt rene køfunktioner til hosttests. |
| `main/display_test.h`, `main/touch_test.h` | Interface til det vedvarende display og touch-taskens opstart. Navnene er historiske. |

Fælles hardwarevalg og grænser samles i headers, så algoritmer og UI bruger
samme kapaciteter, og hardwaretilpasning kan ske uden at ændre programlogik.
Modulinterne konstanter som MQTT-topics, 20-sekunders Wi-Fi-frist og ACK-buffer
ligger som navngivne `#define` i `toolscan_network.c`, fordi kun dette modul
bruger dem. Skærmgeometri og enkelte præsentationsværdier findes stadig lokalt
i UI; projektet er ikke blevet omfattende refaktoreret.

## 4. Buffere, køer og ringbuffere

| Struktur | Type, kapacitet og data |
| --- | --- |
| `rssi_device_t.history` | **Ægte ringbuffer** på 10 `int8_t` RSSI-prøver pr. enhed. `history_next = (history_next + 1) % RSSI_HISTORY_SIZE` overskriver den ældste prøve. `history_count` skelner tom og delvist fyldt buffer. Nulstilles ved faseskift. |
| `rssi_analyzer_t.devices` | Almindeligt array med 50 enhedsposter, identificeret ved adresse **og** adressetype. Det er ikke en ringbuffer. Når tabellen er fuld, kan ældste inaktive post genbruges; aktive poster fortrænges ikke. |
| `report_queue` | FreeRTOS-kø med 32 kopierede BLE-observationer og generationsnumre. Adskiller hurtig hostcallback fra analyse. |
| `display_queue` / GUI `snapshots` | Hver en FreeRTOS-kø med længde 1. `xQueueOverwrite()` bevarer seneste snapshot. Det er ikke RSSI-ringbufferen. |
| Netværkets `commands` / `acks` | FreeRTOS-køer på henholdsvis 4 kommandoer og 8 validerede ACK'er. Fuld kommandokø giver fejl; mistet ACK kan genvindes ved genforsøg med samme ID. |
| `registration_queue_t.items` | Almindeligt array med op til 12 poster, gemt som NVS-blob. Ved gyldig succes-ACK forskydes efterfølgende elementer med `memmove()`. **Ikke en ringbuffer.** |
| `ack_buffer` | 512 bytes, heraf højst 511 bytes besked. Samler MQTT-fragmenter med kontrollerede offsets og længder. Retained ACK'er ignoreres. |
| Katalogcache | Tre afgrænsede arrays: producenter, serier for én producent og modeller for én serie. Parent-ID'er sikrer sammenhæng. Ikke hele backenddatabasen. |
| Display | LVGL drawbuffer på 240×8 pixels, DMA-linje på 240 RGB565-pixels og binær completion-semafor. Ingen fuld framebuffer. |

`analysis_task()` ejer den mutable scannerstate. `network_task()` ejer
netværks-, katalog- og registreringsstate. GUI bruger en kopieret
netværkssnapshot beskyttet af mutex og forsøger uden ventetid at læse den.
Touchkoordinater beskyttes af en kort `portMUX`-critical section. Der foretages
ingen HTTP-kald, NVS-skrivning eller MQTT-netværksventetid fra LVGL-callbacks.
HTTP kan blokere netværkstasken i socket-timeouts; GUI og BLE har egne tasks.

## 5. NVS og permanent lagring

Applikationen bruger ESP32's **flashbaserede NVS**, ikke en fysisk EEPROM og
ikke Arduino EEPROM-emulering. `app_main()` kalder `nvs_flash_init()` og sletter
ikke partitionen ved fejl. `network_init()` åbner namespace `toolscan`.

| NVS-nøgle | Data | Læsning og skrivning |
| --- | --- | --- |
| `settings` | Versionsnummer, senest succesfulde SSID/adgangskode, serverhost, MQTT-port og API-port | Læses ved opstart. Wi-Fi skrives efter modtaget IP og kontrolleret SSID, kun hvis legitimationsoplysninger er ændret. Server gemmes ved brugerens GEM SERVER. |
| `catalog` | API-ID'er og navne, antal og parent-ID'er | Læses ved opstart. Opdateres efter et valideret HTTP 200-katalog, når indholdet ændres. Serverændring rydder cachen før ny server gemmes, så gamle katalog-ID'er ikke vises som nye serverdata. |
| `pending` | Version, antal og op til 12 UUID'er, model-ID'er, BLE-adresser, adressetyper og afvisningsflag | Læses og valideres ved opstart. Skrives ved ny registrering, succes-ACK, ny afvisning og manuel genaktivering af afviste poster. |

Periodiske MQTT-genforsøg, RSSI-målinger, statusopdateringer og afsendelser
skriver ikke til NVS. Afventende/sendt er runtime-tilstande; efter strømsvigt
genindlæses en ubekræftet post som afventende med uændret ID.

Køen ændres først i RAM efter vellykket lagring af den nye blob. En skrivefejl
blokerer efterfølgende registrering/afsendelse indtil genstart, så usikker
lagring ikke rapporteres som succes. Ukendt eller ugyldig køversion blokerer
ligeledes i stedet for at overskrive de eksisterende registreringer. Der er
ingen automatisk sletning af uafklarede poster. Fuld kø vises som fejl.

NVS har intern integritetskontrol og håndtering af afbrudte flashoperationer;
der er ikke tilføjet et eget filsystem eller en egen wear-leveling-algoritme.
Fysisk strømafbrydelse under skrivning skal stadig afprøves. Adgangskoden
hardcodes eller logges ikke. Denne prototype aktiverer ikke NVS-/flashkryptering.

`partitions.csv` beholder NVS på `0x9000` med størrelse `0x6000`, PHY på
`0xF000` og factory-app på `0x10000`. Kun appens størrelse udvides til `0x300000`
(3 MiB) på den oplyste 4 MB-flash. Almindelig flash af bootloader,
partitionstabel og app sletter ikke NVS. Brug ikke `erase-flash`, hvis køen
eller netværksindstillingerne skal bevares. Der er ingen OTA-partition.

## 6. Konkret registeranvendelse gennem ESP-IDF

`toolscan_display_test()` i `main/display_test.c` kalder:

```c
gpio_set_level(TOOLSCAN_LCD_BACKLIGHT, TOOLSCAN_LCD_BACKLIGHT_ON);
```

Headeren sætter GPIO21 og niveau 1. Kaldestien er ESP-IDF
`components/esp_driver_gpio/src/gpio.c::gpio_set_level()` → GPIO-HAL →
`components/hal/esp32/include/hal/gpio_ll.h::gpio_ll_set_level()`.
For et ben under 32 og HIGH skriver sidstnævnte `1 << gpio_num` til
`hw->out_w1ts`. På denne chip er det **GPIO_OUT_W1TS_REG, adresse 0x3FF44008**.
Bit 21 sættes med masken `0x00200000`; write-one-to-set sætter den tilsvarende
GPIO-outputlatch uden read-modify-write af andre ben. LOW bruger tilsvarende
**GPIO_OUT_W1TC_REG, 0x3FF4400C**, write-one-to-clear.

Dette er registeradgang gennem ESP-IDF-driveren. Applikationen indeholder ikke
en direkte `REG_WRITE()` eller håndskrevet GPIO-ISR. Funktionen er kontrolleret
mod både den installerede ESP32-HAL/registerheader og Espressifs
[ESP32 Technical Reference Manual, GPIO-registeroversigt og registerbeskrivelser](https://documentation.espressif.com/ESP32_Technical_Reference_Manual_en.pdf).
Registereksemplet beskriver tænding af backlight, ikke styring af LiPo-opladning
eller IP5328P; sådanne funktioner er ikke implementeret i denne firmware.

## 7. BLE/RSSI-metode og begrænsninger

`start_scan()` bruger passiv scanning med 100 ms interval, 50 ms vindue og
`filter_duplicates = 0`. Flere annoncer fra samme adresse når derfor
`gap_event()` og RSSI-ringbufferen. Sidste legacy-annonce på højst 31 bytes og
annoncetype kopieres, før NimBLE frigiver callbackens datalager.
GUI viser annoncebytes som hex på den valgte kandidats formular. Navn,
manufacturer-data og servicefelter bevares dermed, hvis de findes i denne
annonce; der laves ikke en fuld dekodning eller aktiv scan-response-indhentning.

`rssi_analyzer_begin_near()` fryser medianen af de sidste højst 10
baselineprøver. Baseline kræver mindst fem prøver, seneste prøve højst fire
sekunder gammel og højst 20 dB spænd mellem laveste/højeste prøve i vinduet.
Nærhedshistorikken starter tom. Skærmen beder brugeren holde scanneren stille
under baseline og derefter flytte den tæt på værktøjet under nærhedsscanningen.

`rssi_analyzer_rank()` sammenligner:

`delta = nærhedsmedian − baselinemedian`

`score = nærhedsmedian + delta`.

Dette er en enkel relativ rangeringsscore, ikke meter. Eksemplet -70→-38 giver
delta +32 og score -6, mens -45→-43 giver delta +2 og ikke opfylder 3 dB-kravet.
Kandidater kræver også fem nærhedsprøver og friskhed. Et ustabilt nærhedsvindue
med mere end 20 dB spænd mærkes `RSSI_UNSTABLE`. Kvalificerede kandidater vises
først; scorer inden for 3 point af bedste kandidat markeres tvetydige.
Øvrige enheder vises med deres usikkerhedsgrund og sorteres efter tilgængelig
median. Manglende baseline/nærhed vises som `--`, ikke som et målt 0 dBm.

GUI viser op til otte kandidater pr. side og kan bladre gennem alle 50. Dermed
kan mindst tre vises, når de er fundet. Teksten er **Mest sandsynlige enhed**.
Der foretages intet automatisk valg eller automatisk registrering. Brugeren
vælger en kandidat og bekræfter fysisk enhed med BEKRÆFT OG GEM.

Refleksioner, mennesker, skærmning og radiosameksistens kan ændre RSSI. Median
og stabilitetskontrol reducerer usikkerhed, men beviser ikke hvilken enhed der
er fysisk nærmest. Enheder, der forsvinder, får manglende eller for gamle
målinger. BLE-adresse og type er kun en observationsnøgle. En random/privat
adresse kan rotere og er ikke en garanteret permanent identifikator. Firmware
og backend kan ikke genkende samme fysiske værktøj på tværs af en sådan rotation
uden yderligere stabile producentdata/protokol. GUI angiver begrænsningen.

## 8. Wi-Fi og lokal server

Forside/Indstillinger → WI-FI → SØG NETVÆRK viser op til 16 AP'er med SSID,
dBm og markering af åbne net. Et netværk vælges ved tryk; SSID kan også
indtastes manuelt. LVGL-tastaturet bruges til SSID, adgangskode og serverfelter.
Adgangskoden skjules. CONNECT validerer SSID-længde og kode, afleverer kommandoen
og viser forbindelsesstatus. Åbne net bruger tom kode. WPA-personlige koder
understøttes med 8–63 bytes; enterprise-login og captive portals er ikke implementeret.
ESP32 understøtter her 2,4 GHz. Kun senest succesfulde netværk gemmes til næste boot.

SERVER HOST/IP accepterer IPv4 eller hostname uden URL-skema. Standardværdier
er `raspberrypi.local`, MQTT 1883 og HTTP API 5000; alle tre kan ændres uden
reflash og gemmes i NVS. Udviklingsadressen `10.0.0.215` kan indtastes manuelt.
Den faktiske API-port skal kontrolleres på Pi. Repoets lokale launch-profil
bruger 5142; den er ikke bevis for Pi'ens port.

`CONFIG_LWIP_DNS_SUPPORT_MDNS_QUERIES=y` gør `.local`-opslag mulige gennem
lwIP-resolveren. Der søges ikke efter en tilfældig MQTT-broker. Hvis navn ikke
kan opløses, kan brugeren indtaste IP. Isolering mellem Wi-Fi-klienter,
blokerede porte, ugyldig adgang eller DNS-fejl giver forbindelsesfejl/timeouts.
Der implementeres ingen omgåelse, og fejlteksten påstår ikke at kunne skelne
klientisolering fra en slukket server alene ud fra timeout.

Wi-Fi-status bygger på IP-events, MQTT-status på broker-/SUBACK-events,
API-status på et faktisk HTTP-katalogresultat og registreringsstatus på NVS,
afsendelsesresultat og applikations-ACK. En HTTP 200-status er seneste
katalogtest, ikke en kontinuerlig health-monitor. Der vises ikke en opfundet
backendforbindelse, blot fordi Wi-Fi er forbundet.

## 9. Katalog, MQTT og offline-synkronisering

Den tidligere firmware hentede ikke producent-, serie- eller modeldata.
Dropdowns var deaktiverede placeholders. `fetch_catalog()` kalder nu:

- `GET /api/manufacturers`
- `GET /api/manufacturers/{id}/series`
- `GET /api/series/{id}/models`

Hvert svar forventes at være et JSON-array af objekter med positivt heltal
`id` og tekstfelt `name`. Dette svarformat skal bekræftes mod Pi-backend.
HTTP-status, størrelse, arraygrænse, ID'er, dubletter og navnelængder valideres.
Maksimum er 24 poster pr. svar/niveau, navne under 80 bytes og svar under
12 KiB. For store svar afvises med fejl; der vælges ikke et stiltiende afkortet
katalog eller opdigtede ID'er. Der bruges HTTP uden automatisk redirect.

Når en producent vælges, hentes dens serier; når en serie vælges, hentes dens
modeller. HENT SERIER/MODELLER kan også indlæse det allerede viste første valg.
Cache gemmer kun den sidst hentede sti. Uden Pi kan man vælge de allerede
cachede produkter og oprette køposter; en model, der aldrig er hentet, kan ikke
registreres offline. Serverens katalog skal derfor indlæses før en offline-demo.

`send_pending()` sender på `toolscan/registrations`:

```json
{
  "registrationId": "e7151ec8-0abd-4f20-938f-3bc2e71f947d",
  "toolModelId": 1,
  "bluetoothAddress": "AA:BB:CC:DD:EE:03",
  "addressType": "public"
}
```

ID 1 ovenfor er kun kontrakteksemplet; firmware vælger det faktiske model-ID
fra API'et. Nye registrerings-ID'er genereres med `esp_fill_random()` og UUID
v4-version/variantbits. MQTT bruger `esp_mqtt_client_enqueue()` med QoS 1 og
retain 0. Den interne MQTT-outbox er begrænset til 4096 bytes; den er ikke den
permanente offlinekø. Der er højst én afventet app-ACK ad gangen.

ACK-topic er `toolscan/registrations/ack`. Et MQTT-PUBACK betyder kun, at
brokeren har modtaget pakken. Det sletter aldrig en registrering. Applikations-
ACK skal være komplet, ikke retained, have matchende ID og et anerkendt
successtatusfelt samt positivt `toolId`. Ukendte ID'er og gentagne ACK'er for
fjernede poster ignoreres. En korreleret negativ status bevarer posten som afvist.

Efter 15 sekunder uden app-ACK vises timeout. Efter yderligere 15 sekunder
forsøges igen med samme ID. Genstart og netværkstab ændrer ikke det gemte ID.
En lokal dublet med samme model, adresse og type i køen får ikke et nyt ID.
GUI blokerer gentaget GEM for samme formular efter aflevering.

QoS 1 kan levere dubletter. Backend skal derfor håndhæve idempotens for
`registrationId` og returnere den samme succes ved genforsøg. Permanent
beskyttelse mod nyregistrering af samme værktøj med et nyt ID skal også ligge
i backend; firmware beholder ikke en komplet historik over allerede ACK'ede
værktøjer. Flytbarheden forudsætter, at den konfigurerede server fortsat er
samme Pi/database: køposter med model-ID'er migreres ikke til en anden database.

Den lokale `server/ToolScan.Api/Program.cs` har ved gennemgangen kun `/`,
`/api/health` og `POST /api/tools`. Den indeholder ikke de tre katalogendpoints
eller MQTT-consumer/ACK-flowet. Pi'ens eventuelt nyere server skal levere
ovenstående kontrakt. Serverprojektet er ikke ændret som del af firmwareopgaven.

## 10. Verifikation og resterende hardware-/integrationstest

### Gennemført softwarekontrol

- ESP-IDF 5.5.6-build med original ESP32-target: gennemført. Den samlede
  Wi-Fi/BLE/LVGL-app kræver større partition end den tidligere 1 MiB-app.
  Seneste image er `0x154A50` bytes, cirka 1,33 MiB, med 56 % fri app-partition.
  Det afsluttende build har ingen compiler- eller linkeradvarsler.
- Wi-Fi IRAM-optimeringer er deaktiveret for at få kode og data til at passe.
  LVGL bruger `malloc/free` fra `stdlib.h` i stedet for en statisk 64 KiB-pulje.
  Kandidatsnapshots bruger statuskode frem for 64 bytes statustekst pr. enhed
  i hver kopi. Wi-Fi har seks statiske RX-buffere og højst 16 dynamiske RX-/TX-
  buffere; HTTP-svarbufferen vokser i 1 KiB-trin op til den faste grænse.
  RAM-forbrug og fragmentering ved længere hardwarekørsel skal måles.
- CMake/MSVC med `/W4 /WX`: begge CTest-tests består. RSSI/state-testen har 17
  grupper, herunder 10.000 fulde cyklusser med 50 enheder, stabilitetskontrol
  og kopiering af annoncebytes. Køtesten kontrollerer kapacitet, dubletter,
  genindlæsning af blob, bevaret ID/afvisning, forkerte/duplikerede/ombyttede
  ACK'er og ugyldige blobdata. Hosttest af en blobkopi er ikke en fysisk NVS-test.
- Manuel flash på COM4 er gennemført med `--before no_reset --after no_reset`,
  efter at brugeren satte kortet i download mode. Bootloader, app og
  partitionstabel fik verificeret hash; NVS-området blev ikke slettet.
  Værktøjet identificerede **ESP32-D0WD-V3, revision v3.1**. Automatisk reset
  gav tidligere boot mode `0x13`; brug derfor den manuelle metode på dette kort.
- Den afsluttende RAM-optimerede version er flashet og startede korrekt efter
  reset via RTS. UART viste ELF-hashpræfiks `88b13cff8`,
  `ST7789 initialized for GUI`, `Home screen active` og `XPT2046 ready`.
  To UART-kommandoer `s` gennemførte hver baseline → nærhed → RESULTS, med
  henholdsvis 23 og 20 fundne enheder. Begge havde BLE-fejlkode 0, nul tabte
  rapporter, nul kapacitetstab, nul forsinkede rapporter og `integrity=OK`.
  Baseline-/nærhedsprøver og median/delta blev udskrevet. En ny måling kunne
  startes efter det første resultat. Der blev ikke registreret et værktøj automatisk.
- Fri heap under måling steg fra cirka 31 kB før optimering til 47–48 kB.
  Minimum under den afsluttende test var 39.244 bytes; største frie blok var
  normalt 43.008 bytes. UART bekræftede seks statiske Wi-Fi RX-buffere og 16
  dynamiske RX-/TX-buffere. Dette er en kort test, ikke en langtidsmåling eller
  bevis for RAM-margin under samtidig HTTP/MQTT-trafik.
- UART bekræfter softwareopstart af GUI/touch, ikke fysisk funktion af alle
  skærmknapper eller korrekt kalibrering. Tastatur, Wi-Fi-menu, fysisk NVS-
  strømafbrydelse og alle Pi-forløb er endnu ikke verificerede her.
- Lokale build-/flash-/hosttestlogs findes i
  `firmware/ToolScan.Scanner/build/validation/` (genererede, ikke versionsstyrede).

### Praktisk test før fremlæggelsen

1. Byg i ESP-IDF-terminal fra `firmware/ToolScan.Scanner`: `idf.py build`.
   Flash med `idf.py -p COM4 flash`. Hvis kortet ikke automatisk går i download
   mode, hold BOOT, tryk kort RESET/EN og behold BOOT nede, mens den manuelle
   flashmetode forbinder. Slip BOOT, når værktøjet begynder at skrive (`Writing`).
   Partitionstabellen skal flashes sammen med appen.

   Manuel metode fra ESP-IDF-terminalen, når kortet allerede er i download mode:

   ```powershell
   cd build
   python -m esptool --chip esp32 -p COM4 -b 115200 --before no_reset --after no_reset write_flash "@flash_args"
   ```

   Tryk RESET/EN efter vellykket flash for at starte appen. Brug derefter
   `idf.py -p COM4 monitor` fra firmwareprojektets rod.
2. Afbryd strøm i mindst fem sekunder. Kontroller forside, farver, touch i
   hjørnerne og skærmtastaturet. Udfør flere navigations-/scanforløb og se efter
   watchdog, heapfejl, mistede klik og forkert kalibrering.
3. Scan Wi-Fi, vælg SSID, tast kode og CONNECT. Udfør touchtryk under et
   forbindelsesforsøg. Forkert kode skal give fejl og efterlade skærmen aktiv.
   Tilslut derefter korrekt, genstart og bekræft automatisk genforbindelse.
   Skift manuelt til et andet net og gentag. Kontroller at koden ikke logges.
4. Uden Pi: vælg en utilgængelig serveradresse. Wi-Fi skal kunne være forbundet,
   mens MQTT/API viser fejl. Et gemt katalog må ikke fremstå som en ny HTTP-test.
5. Med Pi: kontroller API'ets bind-adresse/port, de tre katalogers JSON, mDNS og
   manuel IP, Mosquitto-adgang og korrekt SUBACK. Bekræft indbyrdes afhængige
   dropdowns og faktiske model-ID'er i MQTT-JSON.
6. Læg mindst tre BLE-værktøjer frem. Hold stille under baseline og flyt tæt på
   ét værktøj ved nærhedsfasen. Kontroller flere prøver, median/delta,
   usikkerhedsmarkeringer og manuelt valg. Gentag med forsvundet enhed og
   varierende signal; en privat adresse må ikke beskrives som permanent.
7. Indlæs en katalogsti. Sluk Pi/net, registrer en valgt kandidat og kontroller
   Afventer synkronisering. Genstart scanneren: antal og indhold skal bevares.
   Start Pi igen: kontroller QoS 1, matchende ACK og præcis én databasepost.
8. Forsink eller fjern ACK, men lad brokeren kvittere. ESP32 må ikke vise
   Registreret eller tømme køen på PUBACK. Send forkert ID, ukendt status,
   retained ACK, manglende/ugyldigt `toolId`, dublet-ACK og negativ status.
   Kontroller derefter en gyldig `created` og `already_registered`.
9. Fyld de 12 pladser, også med en afvist post. Den 13. skal afvises tydeligt.
   Genaktiver en afvist post og kontroller samme ID. Afbryd strøm før/under/efter
   NVS-skrivning og ACK-behandling; bekræft at køen overlever, eller fejl vises
   uden at gamle data automatisk slettes.

### Filer ændret i denne færdiggørelse

Alle stier nedenfor er relative til projektroden. Forud eksisterende lokale
ændringer i display-/touchdriverne, lockfilen, manifestet og oprydningen af
`managed_components` er bevaret.

| Filer | Ændring |
| --- | --- |
| `firmware/ToolScan.Scanner/main/toolscan_network.c`, `.h` | Nye Wi-Fi-, server-, HTTP-katalog-, MQTT-, ACK- og NVS-funktioner med egen worker-task og snapshots. |
| `firmware/ToolScan.Scanner/main/registration_queue.c`, `.h` | Ny afgrænset registreringskø og validering. |
| `firmware/ToolScan.Scanner/main/toolscan_ui.c`, `.h` | Wi-Fi/servermenu, tastatur, separat status, katalogvalg, bekræftet registrering, køstatus og mere præcise BLE-resultater. |
| `firmware/ToolScan.Scanner/main/ToolScan.Scanner.c` | Netværksopstart og kopiering/publicering af annonce- og baselineoplysninger. |
| `firmware/ToolScan.Scanner/main/rssi_analyzer.c`, `.h`, `rssi_config.h` | Bevaring af annonceringsdata og simpel kontrol af ustabile signaler. Den eksisterende median-/baseline-/rangeringsmetode genbruges. |
| `firmware/ToolScan.Scanner/main/CMakeLists.txt` | Nye moduler og IDF-afhængigheder. |
| `firmware/ToolScan.Scanner/partitions.csv`, `sdkconfig`, `sdkconfig.defaults` | App-plads, RAM-indstillinger, radiosameksistens og mDNS-opslag. |
| `tests/rssi/CMakeLists.txt`, `test_rssi.c`, `test_registration.c` | Udvidet analyseverifikation og nye tests af permanent kø/ACK-regler. |
| `docs/EMBEDDED_IMPLEMENTATION.md`, `docs/touchdisplay.md` | Aktuel teknisk beskrivelse og henvisning fra den historiske displaydokumentation. |
