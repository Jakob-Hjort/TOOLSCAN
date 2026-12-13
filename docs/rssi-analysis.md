# TOOLSCAN – RSSI-analyse

## Problem, prototype og afgrænsning

Prototypen skal hjælpe brugeren med at vælge ét fysisk Bluetooth-værktøj blandt
flere signaler. Den sammenligner en stationær baseline med målinger, mens brugeren
flytter ESP32-scanneren tættere på det ønskede værktøj. Resultatet er en rangeret
liste over mulige kandidater, som senere skal bekræftes af brugeren på displayet.
Der beregnes ingen sikkerhedsprocent, afstand eller garanteret identitet.

Implementeringen er C med ESP-IDF v5.5.6, NimBLE og FreeRTOS på ESP32-D0WD-V3.
Passiv scanning, adressetyper, gentagne observationer, scan-retry og NVS-opstart
er bevaret. Display, touch, registreringer, MQTT, Web API og SQLite er ikke
udvidet i denne fase. NVS bruges fortsat kun ved radioopstart; analysedata
ligger i RAM og forsvinder ved genstart. Ingen hardwareinterrupts eller direkte
registeradgang er tilføjet.

## Moduler og ejerskab

| Fil | Ansvar |
| --- | --- |
| `main/ToolScan.Scanner.c` | BLE-opstart/callback, start/stop i host-tasken, køer, analyse og UART-input/output |
| `main/toolscan.h` | Trådsikker startanmodning til UART og fremtidig touch-knap |
| `main/rssi_config.h` | Konstanter og forsøgsparametre |
| `main/rssi_analyzer.c/.h` | Enhedstabel, ringbuffer, median, baseline og rangering |
| `main/scan_state.c/.h` | Faser, tidsgrænser, færdige resultater og fejltilstand |
| `tests/rssi/test_rssi.c` | Hardwareuafhængige tests af den samme C-kode |

Analyse-tasken er eneste ejer af den mutable enhedstabel og tilstandsmaskine.
UART-tasken modtager kopier af oversigter og læser aldrig direkte i tabellen.
BLE-status og tab af observationer udveksles med C11-atomics. Køer og tasks
allokeres én gang ved opstart. Der udføres ingen heap-allokering pr. BLE-pakke
i applikationskoden; NimBLE/FreeRTOS administrerer desuden deres interne hukommelse.

`scan_state_start()` kaldes kun af analyse-tasken. Fra RESULTS kræver den
bekræftet radiostop og afhentning af det gamle resultat. Et fremtidigt touchmodul
kalder i stedet `toolscan_request_scan()` fra sin task. Funktionen er ikke
blokerende og returnerer `true`, når startanmodningen er kølagt; `false` betyder
optaget/ikke klar. Den samme funktion bruges af UART-input. Anmodningen sendes
som en FreeRTOS-tasknotifikation, og flere samtidige tryk accepteres ikke.
Start åbnes først, efter UART-tasken har udskrevet hele det afsluttede resultat.

## DFD Level 1

Systemgrænsen er scannerens firmware inklusive BLE-controlleren. Diagrammet
viser processer P1–P8, eksterne entiteter E1/E2 og datalagre D1–D5. Pilene er
dataflows, ikke funktionskald eller hardwareledninger.

```mermaid
flowchart LR
    E1["E1: BLE-enheder"] -->|Advertising radiopakker| P1("P1: ESP32 BLE-controller og NimBLE-modtagelse")
    P1 -->|Adresse, type og digital RSSI| P2("P2: NimBLE GAP-callback")
    P2 -->|Observation, generation og monotont tidsstempel| D1[("D1: FreeRTOS observationskø, 32 pladser")]
    D1 -->|Observationer i køorden| P3("P3: Fasevalg og enhedsregistrering")
    P3 -->|Adresse/type, RSSI, tællere, last seen| D2[("D2: RAM-enhedstabel og RSSI-ringbuffere")]
    D2 -->|Seneste op til 10 RSSI-værdier| P4("P4: Medianberegning")
    P4 -->|Median pr. enhed| D2
    P4 -->|Median ved baseline-slut og måleantal| D3[("D3: Baseline i RAM")]
    D2 -->|Nærhedsmedian, antal og alder| P5("P5: Baseline-sammenligning og datakvalitet")
    D3 -->|Gyldig baseline og antal| P5
    P5 -->|Delta, median, score og usikkerhedsårsag| P6("P6: Kandidatudvælgelse og sortering")
    P6 -->|Rangeret slutresultat| D4[("D4: Frosne resultater i RAM")]
    P6 -->|Højst 10 rækker under måling| D5[("D5: Seneste UART-oversigt, kølængde 1")]
    D4 -->|Højst 10 resultatrækker| D5
    D5 -->|Kopi af oversigt og status| P7("P7: UART-visning")
    P7 -->|Fasevejledning, målinger og kandidater| E2["E2: Brugerens serielle terminal"]
    E2 -->|Tasten s| P8("P8: UART-input og startanmodning")
    P8 -->|Startkommando via tasknotifikation| P3
    P3 -->|Ønsket start eller stop via host-event| P1
```

Tidsgrænserne bestemmer, om P3 registrerer baseline- eller nærhedsdata. D3 er
felter i den samme enhedstabel som D2, men vises som et logisk separat lager,
fordi baseline bevares, når nærhedshistorikken nulstilles. D4 er en liste af
rangeringer med indeks til tabellen; tabellen fryses sammen med resultatet.
D5 opdateres af analyse-tasken. P7 er den eneste task, der logger løbende
oversigter. Opstartsfejl logges desuden fra `app_main()`.

RSSI leveres som en digital, fortegnet værdi fra Bluetooth-controlleren gennem
NimBLE. Applikationen laver derfor ingen ADC-konvertering. Radioens interne
modtagelse og signalmåling håndteres af chippen og Bluetooth-stakken; der
programmeres ingen ADC-registre i denne løsning. HCI-værdien 127 betyder
utilgængelig RSSI og ignoreres af analysen.

## Enhedstabel og ringbuffer

Tabellen indeholder højst 50 enheder. Nøglen er alle seks adressebytes **samt
adressetypen**. Samme adresse med forskellig type er to poster. Hver post har
seneste RSSI, median, totalt måleantal, måleantal i den aktuelle fase, monotont
tidspunkt for sidste observation og en ringbuffer med plads til 10 målinger.
Derudover gemmes baseline, baseline-måleantal og baseline-gyldighed.

En ny måling skrives ved `history_next`, og skrivepositionen flyttes modulo
bufferstørrelsen. Når bufferen er fuld, overskrives den ældste værdi.
Medianberegning kræver ikke kronologisk rækkefølge og sorterer en lokal kopi,
så selve ringbufferen bevares. Ubrugte pladser deltager ikke i beregningen.
Ved lige antal bruges gennemsnittet af de to midterste værdier, eksempelvis
−61 og −62 giver −61,5 dBm. Et enkelt udsving i `−62, −60, −85, −61, −59`
giver medianen −61 dBm.

`total_samples` tæller accepterede målinger gennem hele cyklussen for den
bevarede post. `phase_samples` tæller alle accepterede målinger i fasen, mens
medianen kun bruger de seneste højst 10. Tællerne mættes ved `UINT32_MAX`.
`last_seen_ms` er 64-bit monoton tid fra opstart, ikke klokkeslæt/UTC.

En post er inaktiv, når den ikke er set i mindst 15 sekunder. Inaktive poster
skjules i den løbende oversigt. Deres plads genbruges efter behov: først en fri
plads, derefter den ældste inaktive post. Hvis alle 50 er aktive, afvises en ny
adresse, og `table_full` tælles op. Aktive historikker overskrives ikke. Ved
genbrug nulstilles hele posten, inklusive baseline og historik. Inaktive poster
kan således bevares til visning af forsvundne enheder i slutresultatet, indtil
pladsen faktisk behøves.

BLE-enheder med skiftende private adresser bliver separate poster. Der udføres
ingen sammenkædning på grundlag af RSSI eller gæt om identitet; en ny adresse i
nærhedsfasen mangler en gyldig baseline og kan ikke blive kandidat.

## Tilstandsmaskine og tidsgrænser

```mermaid
stateDiagram-v2
    [*] --> IDLE
    IDLE --> BASELINE_SCANNING: BLE klar / automatisk start
    BASELINE_SCANNING --> NEAR_SCANNING: 10 s / gem baseline og nulstil fasehistorik
    NEAR_SCANNING --> PROCESSING: yderligere 10 s
    PROCESSING --> RESULTS: ranger og frys resultater
    BASELINE_SCANNING --> ERROR: BLE afbrudt eller genstartet
    NEAR_SCANNING --> ERROR: BLE afbrudt eller genstartet
    IDLE --> ERROR: BLE-opstartsfejl
    ERROR --> BASELINE_SCANNING: BLE klar igen / ny cyklus
    RESULTS --> BASELINE_SCANNING: radiostop bekræftet, resultat vist, s eller touch-anmodning
```

Fase A varer 10 sekunder. Brugeren skal holde scanneren stille. Ved faseslut
gemmes den seneste median og måleantal for hver enhed. Baseline er kun gyldig
med mindst fem målinger i historikken og en observation højst fire sekunder
gammel ved faseslut. Fase B varer yderligere 10 sekunder. Historikken og
fasetælleren nulstilles ved overgangen, så baseline aldrig blandes ind i
nærhedsmedianen. Brugeren flytter scanneren tættere på målet ved UART-prompten.

Der bruges ingen 10-sekunders blokerende ventefunktioner. Analyse-tasken venter
højst 20 ms på næste observation og behandler tidsgrænser løbende. Observationens
tidsstempel bestemmer fasen, også hvis køen forsinker behandlingen. Faserne er
halvåbne intervaller: en observation præcis ved 10 sekunder tilhører nærhed;
en observation ved 20 sekunder indgår ikke. Køen behandles før overgang på
aktuel tid, og en for sent ankommet observation fra en afsluttet fase afvises
og tælles som `late`.

PROCESSING udfører den begrænsede rangering af højst 50 poster og går straks
videre til RESULTS. Det er en kort synkron beregning i analyse-tasken, ingen
ventefase; derfor ses den normalt ikke som en særskilt UART-oversigt.
Resultaterne og måledata fryses ved faseslut. Analyse-tasken anmoder derefter
NimBLE-host-tasken om at stoppe scanningen. Resultatet afhentes til UART præcis
én gang, efter at stoppet er bekræftet. Der publiceres ingen periodiske
oversigter i RESULTS. Data bliver i RAM, indtil brugeren anmoder om en ny cyklus.
En ny cyklus nulstiller tabellen, ringbuffere, baseline, rangeringer og
cyklussens tabstællere og starter en ny 10+10 sekunders måling uden genstart.

## Kontrolleret NimBLE-stop og forsinkede hændelser

Start, stop og retry udføres i NimBLE-host-taskens eventkø med ét genbrugt
`ble_npl_event`. Analyse-tasken skriver det ønskede radiomål og poster eventet;
den udfører ikke selv HCI-operationer. Dette serialiserer kontrollen med
BLE-callbacks og forhindrer et samtidig retry i at genstarte et ønsket stop.
Også `on_sync()` respekterer radiomålet, så en host-resynkronisering i RESULTS
ikke starter en ny scanning.

Stop udføres med `ble_gap_disc_cancel()`. Returværdi 0 betyder gennemført stop;
`BLE_HS_EALREADY` accepteres som et allerede gennemført stop. En deaktiveret
host accepteres kun som stoppet, hvis der ikke er en aktiv discovery-procedure.
Andre fejl bevarer resultatet og udløser et nyt **stopforsøg**, ikke en ny scan.
Det følger [NimBLEs GAP-kontrakt](https://mynewt.apache.org/latest/network/ble_hs/ble_gap.html).
Den installerede 5.5.6-kilde er desuden kontrolleret: cancellation nulstiller
discovery efter HCI-stop og behøver ikke levere en DISC_COMPLETE-callback.
Bekræftelsen bygger derfor på API-returværdien, ikke på et event, som måske
aldrig kommer.

Ved ønsket stop annulleres retry-timeren. Et allerede kølagt timer-event læser
stadig radiomålet og kan kun bekræfte/gentage stoppet. SDK'ets NPL-eventkø kan
afvise et event ved overbelastning; analyse-tasken genposter derfor det samme
præallokerede kontrol-event højst én gang pr. sekund, indtil start/stop er
bekræftet. Der allokeres ikke et nyt event pr. forsøg.

Forsinkede observationer sikres på flere niveauer: callbacken afviser rapporter,
når scanning ikke længere ønskes; discovery-callbacken og køposter bærer en
generation, så data fra et tidligere scan ignoreres; og tilstandsmaskinen ændrer
aldrig de frosne data i RESULTS. Køen nulstilles ved start af en ny cyklus, og
tidskontrollen afviser gamle faseobservationer. En forsinket transportfejl
kan heller ikke ændre en afsluttet RESULTS-tilstand til ERROR.

Ved BLE-afbrydelse under målingen går analysen til ERROR. Når scanneren er klar
igen, tømmes køen, og en helt ny baseline startes, så ufuldstændige faser ikke
sammenlignes. En generationstæller opdager også en hurtig BLE-genstart mellem
to iterationer. Færdige resultater bevares ved en senere BLE-afbrydelse.

## Kandidatalgoritme og usikkerhed

For en enhed med gyldig baseline og nærhedsmålinger beregnes:

```text
delta_dB = near_median_dBm - baseline_median_dBm
score = near_median_dBm + delta_dB
```

Scoren er en forsøgsvis rangeringsværdi med lige vægt på modtaget signalstyrke
og forbedring. Den er hverken en fysisk afstand eller en kalibreret sandsynlighed.
Eksempelvis giver baseline −78 dBm og nærhed −45 dBm en ændring på +33 dB og
en score på −12. Højere score rangerer først blandt kvalificerede kandidater.

En kvalificeret kandidat kræver alle følgende forhold:

- Gyldig baseline med mindst fem målinger og frisk sidste observation.
- Mindst fem nærhedsmålinger i historikken.
- Sidste nærhedsobservation højst fire sekunder gammel ved vurderingstidspunktet.
- En forbedring på mindst +3 dB.

Hvis de to bedste kvalificerede scores ligger højst 3 fra hinanden, markeres
alle kvalificerede kandidater inden for 3 af topscoren som `USIKKER: tvetydigt
resultat`. Listen udpeger således ingen entydig vinder i dette tilfælde.
Andre usikkerhedsårsager er ingen nærhedsmålinger, gammel observation, for få
målinger, manglende gyldig baseline eller utilstrækkelig signalstigning.
Baseline-gyldighed og måleantal vises desuden særskilt; én statusstreng viser
den første relevante usikkerhedsårsag.

Kvalificerede kandidater sorteres før øvrige poster. Øvrige poster sorteres
efter nærhedsmedian, når en sådan findes. Ved ens rangeringsværdi bruges
måleantal og derefter nylighed som sekundære kriterier; de giver ikke en
sikkerhedsprocent. Selv status `KANDIDAT` efterfølges af `bekraeft manuelt`.
Enheder, som først dukker op i nærhedsfasen, kan være stærke, men får stadig
status usikker og kan ikke rangere foran kvalificerede kandidater.

Ændringer i orientering, skærmning, radiomiljø og enhedens udsendelse kan give
en signalændring uden en tilsvarende afstandsændring. Gentagne pakker er heller
ikke nødvendigvis uafhængige observationer. Parametrene skal justeres med
kendte enheder og gentagne forsøg; denne implementering dokumenterer ikke
algoritmens identifikationsnøjagtighed.

## Konstanter og forsøgsparametre

Alle nedenstående parametre ligger i `main/rssi_config.h`.

| Konstant | Startværdi | Betydning |
| --- | --- | --- |
| `MAX_BLE_DEVICES` | 50 | Maksimalt antal poster |
| `RSSI_HISTORY_SIZE` | 10 | Målinger pr. ringbuffer |
| `MIN_RSSI_SAMPLES` | 5 | Mindste historik til sammenligning |
| `RESULT_INTERVAL_MS` | 2000 | Normal interval mellem UART-oversigter |
| `DEVICE_TIMEOUT_MS` | 15000 | Tid før en plads kan genbruges |
| `BASELINE_DURATION_MS` | 10000 | Varighed af fase A |
| `NEAR_DURATION_MS` | 10000 | Varighed af fase B |
| `CANDIDATE_MAX_AGE_MS` | 4000 | Højst tilladt alder af sidste måling |
| `MIN_RSSI_GAIN_DB` | 3 | Krævet signalstigning |
| `AMBIGUOUS_SCORE_MARGIN` | 3 | Afstand til topscore for tvetydighed |
| `MAX_DISPLAY_DEVICES` | 10 | Maksimale rækker pr. oversigt |
| `REPORT_QUEUE_LENGTH` | 32 | Ventende observationer |
| `ANALYSIS_POLL_MS` | 20 | Ventetid på observationskøen |
| `UART_INPUT_POLL_MS` | 20 | Pause mellem ikke-blokerende UART-læsninger |
| `SCAN_INTERVAL_UNITS` / `SCAN_WINDOW_UNITS` | 160 / 80 | BLE-enheder à 0,625 ms: 100 / 50 ms |
| `SCAN_RETRY_MS` | 1000 | Forsinkelse før nyt scan-forsøg |

## Køer, UART og begreber til H4-rapporten

NimBLE-host-tasken kalder GAP-callbacken i taskkontekst. Den kopierer adresse,
type, RSSI og tidsstempel og kalder `xQueueSend(..., 0)`. Der foretages ingen
sortering, medianberegning eller logning i callbacken. Hvis observationskøen
er fuld, returnerer send-funktionen straks uden at indsætte den nye observation;
de allerede kølagte observationer bevares. `dropped` tælles atomisk op og vises
i næste oversigt. Tallet dækker applikationskøens tab, ikke radiopakker, som
BLE-controlleren aldrig modtog. Disse køsemantikker følger
[ESP-IDFs FreeRTOS API](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32/api-reference/system/freertos_idf.html).

Analyse-tasken har prioritet 4 og udfører beregningerne. UART-tasken har prioritet
2 og kan vente på seriel output uden at eje analysens data. Den får kopier via
en separat kø med længde 1: `xQueueOverwrite()` erstatter en gammel, endnu ikke
udskrevet oversigt. Derved opbygges ingen kø af forældede skærmbilleder.
Det beskytter dataflowet mod UART-ventetid, men eliminerer ikke begrænsninger i
CPU, radiomodtagelse eller samlet hukommelse. Der er endnu ikke udført en
belastningstest af disse køer på hardwaren.

UART viser normalt én oversigt hvert andet sekund med højst 10 aktive enheder.
Faseskift under målingen udløser desuden en oversigt med det samme. Slutresultatet
vises én gang efter bekræftet radiostop og kan også indeholde forsvundne enheder,
markeret usikre. Det bliver ikke overskrevet af en ny cyklus, før UART er færdig.
`active` i
RESULTS er status **ved faseslut**, ikke en påstand om fortsat synlighed.
Kolonnerne viser MAC/type, seneste RSSI, median, baseline, nærhedsmedian,
delta i dB og måleantal baseline/fase/total. Manglende værdier vises som `--`.
ASCII-statusser bruges for at undgå terminalens tegnsætsproblemer.

| Begreb | Forklaring i dette projekt |
| --- | --- |
| Hardwareinterrupt | Et hardwaresignal, der får CPU'en til at reagere på en hændelse. Underliggende drivere håndterer hardwarehændelser; applikationen tilføjer ingen egne interruptkilder. |
| ISR | Interrupt Service Routine: kode udført i interruptkontekst med særlige begrænsninger. Der er ingen applikationsdefineret ISR i denne løsning. |
| BLE-callback | En funktion, NimBLE-host-tasken kalder ved en BLE-hændelse. `gap_event()` er en callback, **ikke en ISR**. Derfor anvendes almindelig `xQueueSend`, ikke `xQueueSendFromISR`. |
| FreeRTOS-task | En selvstændigt planlagt udførelseskontekst med egen stack og prioritet. Her er der NimBLE-host, analyse, UART-output og UART-input. |
| FreeRTOS-kø | En trådsikker kanal, der kopierer faste datameddelelser mellem tasks. Den afkobler modtagelse, behandling og visning. |

Den installerede SDK-kilde `components/bt/host/nimble/nimble/porting/npl/freertos/src/nimble_port_freertos.c`
viser oprettelsen af NimBLE-host-tasken. ESP-IDFs
[BLE discovery-guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32/api-guides/ble/get-started/ble-device-discovery.html)
beskriver advertising og scanning. De linkede vejledninger er fra 5.5-serien;
buildet er verificeret mod den lokalt installerede 5.5.6-kilde.

Relevante H4-emner er derfor problem/prototype, C og ESP-IDF, BLE/UART-kommunikation,
callbacks kontra ISR, task-opdeling, datastrukturer, ringbuffere, medianfiltrering,
tidsstyret state machine, headerfiler/konstanter, RAM-lagring, DFD og anvendelse
af resultater med brugerbekræftelse. Hardware-/registerdelen kan forklare, at
radio, UART og timer benyttes gennem SDK'et, og at applikationen hverken laver
ADC-konvertering eller egen registerstyring. Der skal ikke påstås egne ISRs.

## Hardwareuafhængige tests og build

Testprogrammet bygger de faktiske `rssi_analyzer.c` og `scan_state.c` uden ESP-IDF,
FreeRTOS eller en tilsluttet ESP32. Det er registreret som ét CTest-testprogram
med 16 testgrupper:

1. Ulige median og bevarelse af input.
2. Lige median, halve dBm, én værdi og tom/ugyldig længde.
3. Ringbuffer-overløb og korrekt median af de seneste 10.
4. Adressetype som del af nøglen og utilgængelig RSSI.
5. 50 aktive poster, afvisning af nr. 51 og sikker genbrug af ældste inaktive post.
6. Baseline −78, nærhed −45, delta +33 og adskilte fasehistorikker.
7. Utilstrækkelig baseline.
8. For få nærhedsmålinger.
9. Tvetydige kandidater og stærk enhed uden baseline.
10. Tydeligt forskellige kandidater og negativ/ingen forbedring.
11. Forsvundne enheder, gammel baseline og timeout-grænsen.
12. Fasegrænser, forsinket observation, frosne resultater, fejl og genstart.
13. Ingen enheder og monoton tid større end 32-bit millisekunder.
14. Tidsmæssigt forældet observation og mætning af tællere.
15. Bekræftet stop før resultat/start, idempotent stopbekræftelse, afhentning af
    resultat præcis én gang og uændrede resultater efter sene events/transportfejl.
16. 10.000 fulde cyklusser med 50 enheder og fem målinger pr. enhed i hver fase:
    nulstilling, stopbekræftelse, ny baseline og uændret +33 dB-beregning.
    Kanarieværdier omkring state-objektet kontrollerer overskrivning, og
    MSVC Debugs CRT-heapcheck fandt ingen heapvækst over løkken.

Fra repositoryroden, med en tilgængelig C11-compiler og CMake:

```powershell
cmake -S tests/rssi -B tests/rssi/build
cmake --build tests/rssi/build --config Debug
ctest --test-dir tests/rssi/build -C Debug --output-on-failure
```

På denne Windows-maskine blev generatoren `-G "Visual Studio 17 2022" -A x64`
valgt ved konfigurationen. MSVC bygger med `/W4 /WX`; GCC/Clang med
`-Wall -Wextra -Wpedantic -Werror`. Testene anvender eksplicitte checks, som
ikke slås fra af `NDEBUG`. Windows-testbuildet krævede SDK-opslag uden for
sandboxen, hvilket blev godkendt. Alle 16 testgrupper bestod via CTest.
Stoppet i disse tests er en simuleret transportbekræftelse: de tester den
faktiske tilstandsmaskine og RSSI-kode, men udfører ikke NimBLE-HCI på ESP32.

Firmware bygges fra en ESP-IDF v5.5.6-terminal:

```powershell
cd firmware/ToolScan.Scanner
idf.py build
```

Verificeret 12. december 2026: det afsluttende `idf.py build` gennemførte med
exitkode 0 under ESP-IDF v5.5.6 til `esp32`, uden compiler- eller linkerfejl.
`ToolScan.Scanner.bin` er 472.816 bytes (`0x736f0`); app-partitionen på 1 MiB
har 55 % ledig plads. Buildloggen ligger i
`firmware/ToolScan.Scanner/build/rssi-build.log`. Ved den indledende
CMake-konfiguration kom den allerede kendte Git-ejerskabsdiagnostik for den
installerede SDK under sandbox-brugeren; det forhindrede ikke firmwarebuildet.

Bygning af firmware og hosttests dokumenterer beregninger og kompilering, ikke
fysisk identifikationsnøjagtighed, UART-timing eller købelastning på ESP32.

## Manuel afprøvning på ESP32

Brugeren har afprøvet baseline, nærhed, median og kandidatvalg i den tidligere
version på det fysiske kort. Der er ikke flashet eller udført nye hardwaretests
af stop, UART-genstart eller hukommelse som del af denne ændring.

1. Åbn en ESP-IDF v5.5.6-terminal, og gå til `firmware/ToolScan.Scanner`.
2. Kør `idf.py build`. Når du selv vil flashe, kør `idf.py -p COM4 flash monitor`.
   Den tidligere kendte fejl ved automatisk download er ikke ændret her; brug
   kortets kendte downloadprocedure, hvis den fortsat opstår.
3. Sørg for mindst én kendt BLE-annonsør. Efter start i `BASELINE_SCANNING`
   holdes scanneren stille i 10 sekunder. Kontroller oversigt hver ca. 2 sekunder.
4. Ved `NEAR_SCANNING` flyttes scanneren tættere på den ønskede enhed i de næste
   10 sekunder. Baseline-kolonnen skal forblive konstant; fasetælleren starter igen.
5. Ved RESULTS kontrolleres baseline, nærhed, delta og status. +33 dB skal for
   eksempel svare til −45 minus −78. Kontroller, at BLE vises som stoppet, og
   at kandidaterne ikke udskrives igen efter 2, 4 og 10 sekunders ventetid.
6. Tryk `s` i den aktive monitor uden Enter for et nyt forsøg. Kontroller,
   at en ny baseline starter, at de gamle tællere/data er nulstillet, og at
   nye resultater vises én gang efter ca. 20 sekunder. Tryk også flere gange
   under en måling: de ekstra tryk skal afvises uden en senere skjult genstart.
   Gentag med flere enheder, med to omtrent ens
   kandidater, uden bevægelse og med en enhed, som først tændes i nærhedsfasen.
   Den sidste skal vises uden gyldig baseline. Sluk også en enhed under målingen
   og kontroller, at den ikke bliver kandidat på gamle data.
7. Registrer `dropped`, `table_full` og `late`, kandidatvalg, reelt målværktøj,
   position/orientering og gentagelsesantal. Store tab eller tvetydighed kræver
   et nyt forsøg; status KANDIDAT er ikke en automatisk registrering.
8. Afslut monitoren med Ctrl+]. Dokumenter de faktisk udførte hardwareforsøg
   separat fra de automatiske hosttests.

## UART-input og ESP-IDF Monitor på Windows

Den eksisterende konfiguration bruger UART0 til konsol ved 115200 baud. Der er
ikke ændret GPIO'er, konsolinterface eller UART-driveropsætning. Monitoren kan
åbnes med `idf.py -p COM4 monitor`, når den nye firmware allerede er flashet.
Klik/fokuser terminalen, og tryk almindelig `s` eller `S`, når s-prompten er vist.
Enter er ikke nødvendig; CR/LF fra en eventuel Enter ignoreres. Tegnet behøver
ikke blive ekkoet på skærmen. Tast ikke Ctrl+T først: det er monitorens menu-
escape, ikke et krav for at sende tekst til firmware.

[IDF Monitor](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-guides/tools/idf-monitor.html)
videresender almindelige tastetryk til serielporten. Den installerede Windows-
implementering i `esp_idf_monitor/base/console_reader.py` bruger `msvcrt.kbhit()`
og `getkey()`, så den læser enkelttaster uden at vente på Enter. Firmware læser
én byte ad gangen med `read(STDIN_FILENO, ..., 1)` i en separat task og undgår
dermed `stdin`-streamens linjebuffering. Default-UART-VFS læser ikke-blokerende;
tasken pauser 20 ms mellem læsninger. Se
[ESP-IDFs standard-I/O-vejledning](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32/api-guides/stdio.html).
Der tilføjes ingen fuld console-REPL eller nye UART-drivere til dette ene input.

Luk andre programmer, som holder COM4 åben, og afslut monitoren med Ctrl+]
før terminalen lukkes. Tastaturvej og stop/genstart er undersøgt i den
installerede kildekode og dokumentation, men er endnu ikke interaktivt testet
mod denne firmware på Windows og ESP32.

## Hukommelse ved gentagne cyklusser

En ny cyklus genbruger de samme tabeller, ringbuffere, køer, tasks, NimBLE-stack,
timer og kontrol-event. Ingen af disse initialiseres eller allokeres igen af
startfunktionen. Der genstartes kun discovery og nulstilles eksisterende data.
De 10.000 hostcyklusser kontrollerer analyse-/state-modulernes hukommelse, ikke
NimBLE- og driverhukommelse på chippen.

Firmware udskriver `Heap free`, `minimum`, `largest` og `integrity` med resultatet.
`minimum` er det laveste observerede frie heap siden opstart, ikke en måling af
lækage pr. cyklus. Ved afsluttet scanning køres `heap_caps_check_integrity_all(false)`;
under målingen står integritetsfeltet som `not_checked`. For en fysisk
langtidstest gennemføres eksempelvis 100 cyklusser med `s`; noter især fri heap
og største frie blok efter opvarmning i de første cyklusser. De skal ikke falde
vedvarende, og integritet skal forblive OK. Et enkelt fald i minimum er ikke i
sig selv en lækage. Denne hardware-langtidstest er endnu ikke udført.
