# Shelly2Solis

**Nulleinspeisung für Solis-Hybridwechselrichter mit einem Shelly Pro 3EM statt eines zusätzlichen Modbus-Zählers.**

Ein ESP32 liest den **Shelly Pro 3EM** per WLAN aus und gibt sich am Zähler-Anschluss (Meter-Port) des
Solis-Wechselrichters als **Acrel ACR10R** aus (Modbus RTU, Adresse 1, 9600 8N1). Der Solis regelt dann
anhand der Shelly-Messung auf Nulleinspeisung, so als hinge sein eigener Zähler dran.

Entwickelt und im Dauerbetrieb getestet mit einem **Solis RAI-3K-48ES-5G** (Hybrid, 48-V-Akku).
Andere Solis-Modelle, die einen Acrel-Zähler unterstützen, sollten genauso funktionieren, sind aber nicht getestet.

![Webinterface](docs/webinterface.png)

> ### English summary
> Shelly2Solis is ESP32 firmware (Arduino / PlatformIO) that polls a **Shelly Pro 3EM** energy meter over
> Wi-Fi (HTTP RPC) and emulates an **Acrel ACR10R** meter on the RS485 meter port of a **Solis** hybrid
> inverter (Modbus RTU slave, address 1, 9600 8N1, FC03 registers 0..64, polled every 0.5 s). This gives you
> zero-export control without buying the Solis meter. Features: captive-portal Wi-Fi setup, web UI with live
> values, chart and diagnostics, failsafe (stops answering when Shelly data is stale), Shelly polling
> synchronised to the inverter's requests, adjustable offset / gain / reply delay, a "charge from grid" mode,
> an auto-tuning mode and OTA updates. Wiring: ESP32 GPIO17 (TX) → RS485 DI, GPIO16 (RX) ← RO, GPIO4 → DE/RE
> (not needed for auto-direction modules), A/B to the inverter's meter terminals. See the diagram below.
> Documentation is in German; feel free to open an issue in English.

---

## Inhalt

1. [Haftungsausschluss](#haftungsausschluss)
2. [Wie es funktioniert](#wie-es-funktioniert)
3. [Was man braucht](#was-man-braucht)
4. [Schaltplan](#schaltplan)
5. [Firmware bauen und flashen](#firmware-bauen-und-flashen)
6. [Ersteinrichtung (WLAN und Shelly)](#ersteinrichtung-wlan-und-shelly)
7. [Einstellungen am Solis](#einstellungen-am-solis)
8. [Webinterface und Einstellungen](#webinterface-und-einstellungen)
9. [Updates per WLAN (OTA)](#updates-per-wlan-ota)
10. [Registerbelegung](#registerbelegung)
11. [Werkzeuge für die Fehlersuche](#werkzeuge-für-die-fehlersuche)
12. [Fehlersuche](#fehlersuche)
13. [Sicherheit](#sicherheit)
14. [Lizenz](#lizenz)

---

## Haftungsausschluss

Dies ist ein privates Bastelprojekt, kein zertifiziertes Produkt. Nutzung auf eigene Gefahr.

* Arbeiten im Zählerschrank und am Wechselrichter dürfen nur von einer **Elektrofachkraft** ausgeführt werden.
  Der ESP32 selbst arbeitet nur mit Kleinspannung, der Shelly Pro 3EM aber mit Netzspannung.
* Der Solis verlässt sich für die Einspeisebegrenzung auf die Werte des ESP32. Fällt der aus oder liefert
  falsche Werte, kann mehr eingespeist werden als erlaubt. Ist für deine Anlage eine Einspeisebegrenzung
  **vorgeschrieben** (z. B. Netzbetreiber-Auflage), prüfe, ob eine Lösung ohne zugelassenen Zähler zulässig ist.
* Den Failsafe des Solis (siehe unten) unbedingt einschalten.
* Keine Gewähr für Schäden an Wechselrichter, Akku oder Anlage und für Garantieverlust.

Shelly, Solis und Acrel sind Marken ihrer jeweiligen Inhaber. Dieses Projekt steht in keiner Verbindung zu ihnen.

## Wie es funktioniert

```
 Hausanschluss                       Heim-WLAN                         Meter-Port (RS485)
┌──────────────┐   HTTP-RPC    ┌────────────────────┐   Modbus RTU   ┌─────────────────────┐
│ Shelly Pro   │ ────────────► │ ESP32              │ ◄────────────► │ Solis Wechselrichter│
│ 3EM          │  alle ~0,5 s  │ + RS485-Modul      │  9600 8N1      │ (fragt "Acrel" ab)  │
└──────────────┘               │ spielt Acrel ACR10R│  Adresse 1     └─────────────────────┘
                               └────────────────────┘
```

* Der Solis fragt alle 0,5 s `01 03 0000 0041` ab (Funktion 03, Register 0–64). Der ESP32 antwortet mit
  Spannung, Strom, Wirkleistung usw. aus den letzten Shelly-Werten (FC04 wird ebenfalls beantwortet).
* Die Wirkleistung ist standardmäßig die **Summe der drei Phasen**. Deutsche Zweirichtungszähler saldieren
  über alle Phasen, also zählt nur die Summe. Der einphasige Solis deckt damit rechnerisch auch den Verbrauch
  auf den anderen Phasen.
* Der ESP32 regelt nicht selbst, das macht der Solis. Der ESP32 liefert ihm nur die Messung
  (optional mit Offset, Verstärkung und Lademodus verändert).
* **Failsafe:** Sind die Shelly-Daten älter als eingestellt (Standard 3 s), antwortet der ESP32 nicht mehr.
  Der Solis meldet dann einen Zählerfehler und geht in seinen Failsafe-Zustand.
* Die Shelly-Abfrage wird zeitlich an die Anfragen des Solis gekoppelt, damit jede Solis-Anfrage eine
  frische Messung bekommt.

## Was man braucht

| Teil | Hinweis |
|---|---|
| ESP32-Board | jedes übliche „ESP32 DevKit“ / ESP32-WROOM-32 (PlatformIO-Board `esp32dev`) |
| RS485-Modul für 3,3 V | z. B. **MAX3485**-Modul, oder ein „TTL-zu-RS485“-Modul mit **automatischer Richtungsumschaltung** (dann ohne DE/RE-Leitung). Getestet mit einem Auto-Richtungs-Modul. |
| USB-Netzteil 5 V | ≥ 0,5 A, versorgt den ESP32 über USB |
| Kabel zum Solis | verdrilltes Adernpaar, z. B. ein Paar aus einem Netzwerkkabel |
| Shelly Pro 3EM | im selben Netz erreichbar, mit fester IP-Adresse (im Router reservieren) |
| PC mit VS Code + PlatformIO | zum ersten Flashen per USB |

Ein vorhandener Acrel-/Solis-Zähler wird **nicht mehr gebraucht** und muss vom Bus abgeklemmt werden
(es darf nur ein Gerät mit Adresse 1 am Bus sein).

## Schaltplan

![Schaltplan](docs/schaltplan.svg)

| ESP32 | RS485-Modul | Bemerkung |
|---|---|---|
| 3V3 | VCC | Modul mit 3,3 V betreiben |
| GND | GND | |
| GPIO17 (TX2) | DI (bei Auto-Modulen oft „TXD“ beschriftet) | Daten zum Bus |
| GPIO16 (RX2) | RO (bei Auto-Modulen oft „RXD“ beschriftet) | Daten vom Bus |
| GPIO4 | DE + RE (gebrückt) | **nur** bei MAX485/MAX3485; bei Auto-Modulen frei lassen |

| RS485-Modul | Solis Meter-Anschluss |
|---|---|
| A (+) | RS485 A / + |
| B (−) | RS485 B / − |

* Die A/B-Adern kommen dorthin, wo vorher der Acrel-Zähler angeschlossen war. Die genaue Pinbelegung der
  Solis-Buchse steht im Handbuch des Wechselrichters.
* Die Beschriftung von Auto-Richtungs-Modulen ist nicht einheitlich. Kommt keine Kommunikation zustande,
  zuerst A/B tauschen, dann TX/RX. Dabei geht nichts kaputt.
* Ein 120-Ω-Abschlusswiderstand ist bei kurzen Leitungen (wenige Meter) meist nicht nötig. Viele Module haben ihn schon eingebaut.
* Andere Pins: `include/config.example.h` nach `include/config.h` kopieren und dort
  `RS485_RX_PIN`, `RS485_TX_PIN`, `RS485_DE_PIN` ändern (`-1` = kein DE/RE-Pin, Auto-Modul).
  Der Standard `RS485_DE_PIN 4` schadet bei Auto-Modulen nicht.

## Firmware bauen und flashen

1. [VS Code](https://code.visualstudio.com/) und die Erweiterung **PlatformIO IDE** installieren.
2. Dieses Repository herunterladen (`git clone` oder „Code → Download ZIP“) und den Ordner in VS Code öffnen.
3. `include/config.example.h` nach `include/config.h` kopieren und anpassen. Wichtig:
   * `OTA_PASSWORD` und `AP_PASSWORD` auf eigene Passwörter ändern (mindestens 8 Zeichen).
   * Das gleiche OTA-Passwort in `platformio.ini` bei `--auth=` eintragen.
   * ggf. Pins (siehe oben).

   Ohne `config.h` werden die Standardwerte aus `config.example.h` benutzt.
4. ESP32 per USB anschließen und flashen:
   ```
   pio run -e esp32dev -t upload
   pio device monitor
   ```
   (oder in VS Code unten in der PlatformIO-Leiste „Upload“ und „Monitor“).
   Unter Windows liegt `pio` unter `%USERPROFILE%\.platformio\penv\Scripts\pio.exe`, falls es nicht im PATH ist.
5. Im seriellen Monitor (115200 Baud) erscheint `Shelly2Solis <Version> startet`.

## Ersteinrichtung (WLAN und Shelly)

1. Beim ersten Start (oder wenn kein WLAN erreichbar ist) öffnet der ESP32 das WLAN
   **„Shelly2Solis-XXXX“** mit dem `AP_PASSWORD` (Standard `shelly2solis`).
2. Mit dem Handy verbinden. Die Einrichtungsseite öffnet sich automatisch, sonst `http://192.168.4.1/` aufrufen.
3. Unter „Einstellungen“: „WLANs suchen“, Heim-WLAN wählen, Passwort und die **IP-Adresse des Shelly Pro 3EM**
   eintragen, „Speichern und neu starten“.
4. Sobald der ESP32 im Heim-WLAN ist, schaltet er das Einrichtungs-WLAN ab. Hängt noch ein Handy daran, bleibt
   es bis zu 1 Minute offen und zeigt die neue IP an.
5. Danach erreichbar unter `http://shelly2solis.local/` oder unter seiner IP (im Router nachsehen).

Klappt die Verbindung nicht (falsches Passwort, Netz nicht gefunden), geht er zurück ins Einrichtungs-WLAN und
zeigt den Grund in der Diagnose. Alle 60 s versucht er es erneut. **BOOT-Taste 5 s halten** löscht die WLAN-Daten.

**Shelly Pro 3EM:** Profil „Triphase“ (Standard). Die Stromwandler so einbauen, dass Netzbezug positiv angezeigt
wird; sonst im Webinterface „Shelly-Messung umkehren“ wählen. Der Shelly braucht keine Cloud, nur lokalen Zugriff
per HTTP (ohne Passwortschutz).

## Einstellungen am Solis

* **Zählertyp:** Acrel, 1-phasig (bei Solis meist „Acrel 1 Phase“; der Menüpunkt heißt je nach Firmware
  „Meter Select“ o. ä. unter den erweiterten Einstellungen). Zähler-Position: Netz (Grid).
* **Export-Begrenzung** einschalten und auf den gewünschten Wert stellen (z. B. 0 W).
* **Failsafe** (Export-Limit-Failsafe) einschalten, damit der Solis bei einem Zählerfehler nicht frei einspeist.
* Nach dem Anschließen zeigt der Solis die Leistung am Zähler an, und im Webinterface zählt „Anfragen vom Solis“ hoch.

Hinweis: Die kWh-Zählerstände kommen vom Shelly. Die Energiestatistik im Solis / SolisCloud macht beim
Umstieg von einem echten Zähler daher einmalig einen Sprung.

## Webinterface und Einstellungen

Die Seite zeigt **Live-Werte**, einen **Verlauf** (letzte 100/300/600 Messungen, Netz und an den Solis gemeldeter
Wert, mit Statistik), den **Lademodus**, **Selbstlernen**, eine **Diagnose** (WLAN, Shelly-Antwortzeiten und
Fehler, Solis-Anfragen, Datenalter, ungültige Bytes am Bus, freier Speicher, Neustartgrund) und ein
**Ereignisprotokoll** der letzten 40 Auffälligkeiten.

| Einstellung | Standard | Bedeutung |
|---|---|---|
| WLAN / Passwort | – | Heim-WLAN |
| Shelly-Adresse | – | IP oder Hostname des Shelly Pro 3EM |
| Leistung für den Solis | Summe | Summe aller 3 Phasen (empfohlen) oder nur Phase A/B/C |
| Offset | 0 W | Solis regelt auf ca. diesen Bezug, z. B. 20 = immer etwas Bezug, kaum Einspeisung |
| Shelly-Messung umkehren | nein | wenn die Wandler verkehrt herum sitzen (Bezug wird negativ angezeigt) |
| Vorzeichen zum Solis umkehren | ja | so regelt der Solis RAI stabil; nur ändern, wenn der Solis „wegläuft“ statt zu regeln |
| Regelverstärkung (gain) | 1 | skaliert den gemeldeten Wert. 0,5 = Solis sieht den halben Fehler: weniger Überschwingen, etwas langsamer |
| Lademodus: Rampe (ramp) | 20 s | Start/Stop des Lademodus wird eingeblendet statt als Sprung gemeldet |
| Modbus-Wartezeit (rdelay) | 10 ms | Pause zwischen Solis-Anfrage und Antwort. Bei gelegentlichen Zählerfehlern auf 20–30 ms erhöhen |
| Abfrage an Solis koppeln (sync) | ja | Shelly-Messung kommt immer kurz vor der nächsten Solis-Anfrage |
| Shelly-Abfrageintervall | 500 ms | 200–10000 ms; bei Kopplung nur aktiv, solange der Solis nicht fragt |
| Failsafe: max. Datenalter | 3000 ms | danach antwortet der ESP32 nicht mehr (mind. 2 × Intervall + 500 ms) |

Hinweis: Der Shelly Pro 3EM aktualisiert seine Werte nur etwa einmal pro Sekunde. Schnellere Abfragen bringen
daher wenig.

**Akku laden (Einspeisung simulieren):** Leistung und Dauer eingeben, „Laden starten“. Dem Solis wird die
Shelly-Leistung minus diesem Wert gemeldet, er nimmt dafür zusätzlich Strom aus dem Netz und lädt den Akku.
Nach Ablauf, mit „Stop“ oder nach einem Neustart ist wieder normale Nulleinspeisung aktiv. Per Skript:

```
curl -X POST -d "on=1&watts=1500&minutes=60" http://shelly2solis.local/api/charge
curl -X POST -d "on=0" http://shelly2solis.local/api/charge
```

**Selbstlernen:** testet Kombinationen aus Abfrageintervall (300–2000 ms) und Offset (0–100 W) über mehrere
Runden (3 Runden ≈ 3¼ h) und speichert die Kombination mit den geringsten Kosten
(Bezug + Gewicht × Einspeisung). Versuche, bei denen der Solis nicht regelt, werden verworfen und wiederholt.

**JSON-API:** `/api/status`, `/api/config`, `/api/history`, `/api/events`, `/api/tune`, `/api/scan`,
`POST /api/charge`, `POST /save`, `POST /restart`, `POST /forget` (WLAN-Daten löschen).

## Updates per WLAN (OTA)

Nach dem ersten Flashen per USB geht es auch ohne Kabel, beide Wege brauchen das OTA-Passwort:

* **PlatformIO:** `pio run -e ota -t upload`. Findet Windows `shelly2solis.local` nicht, die IP angeben:
  `pio run -e ota -t upload --upload-port 192.168.x.y`.
* **Webinterface**, Abschnitt „Firmware-Update“: `pio run -e esp32dev` bauen, dann
  `.pio/build/esp32dev/firmware.bin` auswählen, Passwort eingeben, hochladen. Der ESP32 startet danach neu.

Während des Updates antwortet der ESP32 dem Solis kurz nicht (der Solis meldet ggf. kurz einen Zählerfehler).

## Registerbelegung

Aus dem Mitschnitt eines echten Acrel ACR10R am Solis (deckt sich mit der Acrel-1-Phase-Map aus GrugBus):

| Reg | Typ | Inhalt | Quelle |
|---|---|---|---|
| 0–1 | U32 | Gesamtenergie 0,01 kWh | Bezug + Einspeisung |
| 10 | | 1 (konstant) | wie Original |
| 11 | U16 | Spannung 0,1 V | Shelly Phase A (bzw. gewählte Phase) |
| 12 | U16 | Strom 0,01 A | Scheinleistung / Spannung |
| 13 | S16 | Wirkleistung W | Regelgröße für den Solis (Summe der Phasen, mit Offset/Gain/Lademodus) |
| 14 | S16 | Blindleistung var | √(S² − P²) |
| 15 | S16 | Scheinleistung VA | Shelly `total_aprt_power` |
| 16 | S16 | Leistungsfaktor 0,01 | P / S |
| 17 | U16 | Frequenz 0,01 Hz | Shelly Phase A |
| 21 | | 0x0101 (konstant) | wie Original |
| 34, 35 | | 1 (konstant) | wie Original |
| 60–61 | S32 | Bezug 0,01 kWh | Shelly `EMData.total_act` |
| 62–63 | S32 | Einspeisung 0,01 kWh | Shelly `EMData.total_act_ret` |

## Werkzeuge für die Fehlersuche

Beide Skripte brauchen Python 3 und `pip install pyserial` sowie einen USB-RS485-Adapter.

* `tools/poll_like_solis.py COM4` fragt den ESP32 genau wie der Solis ab und zeigt die dekodierten Werte.
  Zum Testen am Schreibtisch: Adapter A–A, B–B an das RS485-Modul, **Wechselrichter dabei nicht am Bus**.
* `tools/bus_monitor.py COM4 [log.csv]` hört passiv am laufenden Bus zwischen Solis und ESP32 mit
  (Adapter parallel an A/B, sendet nichts). Meldet Anfragen ohne Antwort, CRC-Fehler, Pausen im Polling und
  schreibt eine Minutenstatistik. Unter Linux statt `COM4` z. B. `/dev/ttyUSB0`.

## Fehlersuche

| Symptom | Ursache / Abhilfe |
|---|---|
| Solis zeigt dauerhaft Zählerfehler, „Anfragen vom Solis“ bleibt 0 | Verdrahtung: A/B tauschen, bei Auto-Modulen TX/RX tauschen; Zählertyp im Solis prüfen; alten Zähler abgeklemmt? |
| Anfragen kommen an, Solis meldet trotzdem Fehler | Shelly nicht erreichbar → Failsafe schweigt (siehe Diagnose „Shelly-Fehler“, Datenalter). Shelly-IP prüfen |
| gelegentliche Zählerfehler | Modbus-Wartezeit (rdelay) auf 20–30 ms erhöhen; Diagnose „Ungültige Modbus-Bytes“ und „Bus belegt während der Wartezeit“ beobachten; ggf. `bus_monitor.py` |
| Solis regelt in die falsche Richtung / läuft weg | „Vorzeichen zum Solis umkehren“ umstellen |
| Bezug wird im Webinterface negativ angezeigt | „Shelly-Messung umkehren“ |
| Regelung schwingt (z. B. nach Lastsprüngen) | Regelverstärkung auf 0,5–0,7 senken; Offset 20–50 W gegen Einspeisespitzen |
| ESP32 nicht im WLAN | Einrichtungs-WLAN „Shelly2Solis-XXXX“ suchen, Diagnose zeigt den Grund; BOOT 5 s = WLAN-Daten löschen |
| OTA aus PlatformIO bricht ab | IP statt `.local` verwenden oder Update über das Webinterface |

Alle Rohdaten gibt es als JSON unter `/api/status`, Ereignisse unter `/api/events`.

## Sicherheit

* Das Webinterface hat **kein Login**. Jeder im Heim-WLAN kann Einstellungen ändern. Nicht ins Internet freigeben.
* Firmware-Updates sind durch das OTA-Passwort geschützt. **Standardpasswörter vor dem Flashen ändern**
  (`include/config.h` und `platformio.ini`).
* Das WLAN-Passwort wird nur im Flash des ESP32 gespeichert und von der API nie zurückgegeben.

## Lizenz

Copyright (C) 2026 Anselm45h. Veröffentlicht unter der [GNU General Public License v3.0](LICENSE).

Du darfst den Code frei nutzen, ändern und weitergeben. Weitergegebene oder veränderte Versionen (auch als
fertige Firmware) müssen ebenfalls unter der GPL-3.0 mit Quelltext veröffentlicht werden. Keine Gewährleistung.

Beiträge, Erfahrungsberichte mit anderen Solis-Modellen und Issues sind willkommen.
