
# TOOLSCAN

Embedded IoT-projekt – Håndholdt Bluetooth-scanner til registrering af elværktøj.

## Projektbeskrivelse

TOOLSCAN er en prototype, der skal undersøge, om Bluetooth Low Energy (BLE) og signalstyrke (RSSI) kan bruges til at identificere én bestemt Bluetooth-enhed blandt flere signaler.

## Teknologier

- ESP32 – C / ESP-IDF
- Bluetooth Low Energy (BLE)
- Raspberry Pi
- ASP.NET Core Web API – C#
- SQLite
- Wi-Fi / HTTP / JSON
- NVS til lokal datalagring

## Projektstruktur

- `firmware/` – ESP32-program
- `server/` – Raspberry Pi Web API
- `simulator/` – Simulerede Bluetooth-enheder
- `tests/` – Tests
- `docs/` – Dokumentation

## Status

Projektet er under udvikling.

Første fase er opsætning af GitHub, Web API og simulation af BLE-data.

## Udvikler

Jakob Hjort (AppleJack)
