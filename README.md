# esp32-s2-mini-cec-bridge

HDMI-CEC-Bridge mit ESP32-S2 (Lolin S2 mini), gedacht für UxPlay auf einem Intel NUC.

Der Intel NUC D34010WYK/WYB hat an seiner Mini-HDMI-Buchse keinen CEC-Controller. Das
Signal ist aber auf dem Board herausgeführt. Ein ESP32-S2 (Lolin/Wemos S2 mini) übernimmt
dort CEC per Bitbang und meldet sich am Bus als Playback Device an. Gesteuert wird er über
USB vom Proxmox-Host oder per WLAN (Weboberfläche, REST-API, curl). UxPlay schaltet damit
beim Verbinden den TV ein und auf den eigenen Eingang.

```
 TV (JVC/Vestel) ══ HDMI ══ NUC Mini-HDMI ── CEC ── Custom-Solutions-Header Pin 3
                                                         │
                                       ESP32-S2 (GPIO5, open-drain)
                                        │ USB-CDC (interner USB-Header)   │ WLAN
                                        ▼                                 ▼
 Proxmox-Host: tvcecd ── /run/tvcec/{tvcec.sock,cmd} ──bind──▶ LXC: uxplay -hook uxplay-cec-hook
               tvctl                                                   tvctl / FIFO
                                                           Browser/curl ▶ http://tvcec.local/
```

| Verzeichnis | Inhalt |
|---|---|
| `firmware/` | PlatformIO-Projekt (Arduino-Core 2.0.17), Bus-Simulation unter `firmware/test/` |
| `hid-fuzz/` | Hilfsfirmware: S2 mini als USB-Tastatur am TV, probiert Codes fürs Menü durch |
| `host/` | `tvcecd.py` (Daemon), `tvctl` (CLI), `uxplay-cec-hook`, systemd/tmpfiles/udev, Installer |

UxPlay bekommt dafür die Option `-hook <fn>` (Fork [SaulGoodman1337/UxPlay](https://github.com/SaulGoodman1337/UxPlay)), siehe [UxPlay-Anbindung](#uxplay-anbindung).

## Hardware

### Teile

- Lolin/Wemos **S2 mini** (ESP32-S2, natives USB)
- 1 kΩ Widerstand (optional, siehe unten)
- 2,0-mm-Buchsenleisten oder Dupont-Crimpkontakte im 2,0-mm-Raster für die NUC-Header
- kurzes USB-C-Kabel zum Aufschneiden (für den internen USB-Header)
- optional: N-MOSFET 2N7002/BSS138 plus 100 kΩ für den Power-Taster

### Verdrahtung (D34010WYB, Quelle: Intel TPS, Tabellen 15, 18, 20)

**System ID / Custom Solutions Header** (Oberseite, Item B, 2,0 mm):

| Header-Pin | Signal | S2 mini |
|---|---|---|
| 3 | HDMI_CEC | über 1 kΩ an **GPIO5** |
| 2 | GND | GND |
| 9 | 5 Vsby (max. 2 A) | **VBUS/5V-Pin** |

**Dual-Port USB-2.0-Header** (Unterseite, Item E, 2,0 mm), hier zum USB-C-Stecker des S2 mini:

| Header-Pin | Signal | USB-Kabel |
|---|---|---|
| 3 bzw. 4 | D− (Port A bzw. B) | weiß |
| 5 bzw. 6 | D+ (Port A bzw. B) | grün |
| 7 bzw. 8 | GND | schwarz |
| 1/2 (+5 V) | **nicht anschließen** | rot: isolieren |

Der ESP läuft aus **5 Vsby**. Diese Schiene ist auch bei ausgeschaltetem NUC (S5) aktiv.
Deshalb bleibt der ESP immer am Bus, belastet die CEC-Leitung nie im stromlosen Zustand und
kann den NUC bei Bedarf einschalten. Die +5 V des USB-Headers bleiben offen, damit nicht zwei
Quellen parallel einspeisen. Die Zuordnung Port A/B (ungerade/gerade Pins) vor dem Anschließen
mit dem Multimeter gegen GND prüfen.

**Vor dem Anschließen messen:** Header-Pin 3 gegen Pin 2 bei eingeschaltetem TV mit aktiviertem
CEC. Erwartet werden etwa 3,3 V, also der Pull-up des TVs. Die TPS nennt keinen Pegel. Liegen
dort ca. 5 V an, **nicht** an den ESP anschließen, denn der ESP32-S2 ist nicht 5-V-tolerant.

#### Muss der 1-kΩ-Widerstand sein?

Nein. Die Firmware treibt den Pin nur open-drain (low ziehen oder loslassen). Den Strom begrenzt
dann der Pull-up des TVs (27 kΩ, ca. 0,12 mA). Der Widerstand schützt gegen eine falsche
Firmware, die den Pin push-pull high treibt, während der TV low zieht (sonst ca. 40 mA
Treiberstrom, mit 1 kΩ höchstens 3,3 mA), und gegen ESD und Transienten vom Kabel. Den
Low-Pegel hebt er nur auf 3,3 V · 1k/28k ≈ 0,12 V an (Grenze 0,6 V). Sinnvoll sind 100 Ω
bis etwa 2,2 kΩ.

#### Pull-up

Die Firmware schaltet den internen Pull-up des ESP (ca. 45 kΩ) ein. Parallel zu den 27 kΩ des
TVs ist das unkritisch, denn nach Spec trägt ohnehin jedes CEC-Gerät einen Pull-up bei. Ohne
ihn würde die Leitung frei floaten, wenn der TV vom Netz getrennt ist. Abschalten lässt er sich
mit `-DCEC_INTERNAL_PULLUP=0`.

#### Optional: NUC per CEC/ESP einschalten

Front-Panel-Header (Unterseite, Item H): Pin 6 `POWER_SWITCH#`, Pin 5 GND. Den Pin nicht direkt
an den ESP legen, weil der Pull-up-Pegel unbekannt ist. Stattdessen einen N-MOSFET verwenden:
Drain an Pin 6, Source an GND, Gate über 100 Ω an GPIO7, dazu 100 kΩ Gate→GND. In
`platformio.ini` `-DPWRBTN_GPIO=7` setzen. Danach drückt `pwrbtn [ms]` den Taster.

#### Hardware-Fallback: GPIO0 und EN herausführen

Für den Fall, dass eine Firmware hängt und OTA nicht mehr geht: **GPIO0** (Taster „0“) und
**EN** (Taster „RST“) des S2 mini auf zwei Pins oder Taster führen, die bei geschlossenem
Gehäuse erreichbar sind. Ablauf: GPIO0 auf GND halten, EN kurz auf GND tippen, GPIO0 loslassen.
Der ESP startet dann den ROM-Bootloader. Der meldet sich über denselben internen USB-Anschluss
als `303a:0002`, und man flasht vom Host aus mit `pio run -e usb -t upload` (oder
`esptool.py --chip esp32s2 write_flash 0x0 …`).

## Firmware

### Bauen und Flashen

```bash
cd firmware
pio run -e usb -t upload          # erstes Mal per USB (vorher BOOT+RST, siehe oben)
pio device monitor                # Textprotokoll direkt testen, "help"
```

Ohne PlatformIO-Rechner geht es auch direkt am NUC: `pip install platformio` auf dem Host oder
in einem Container mit durchgereichtem `/dev/ttyACM0`.

Konfiguration: `CEC_GPIO` (Standard 5), `PWRBTN_GPIO` (Standard −1 = aus) und
`CEC_INTERNAL_PULLUP` (Standard 1) in `platformio.ini`.

### WLAN und OTA

**Ersteinrichtung ohne USB (Setup-AP):** Ohne gespeichertes WLAN spannt die Bridge den AP
`tvcec-setup-XXXX` auf (XXXX = Ende der MAC). Er ist mit WPA2 geschützt, das Passwort ist
`tvcec-setup` und lässt sich mit `wifi appsk <pw>` ändern. Nach dem Verbinden öffnet das
Captive Portal die Seite `http://192.168.4.1/setup`. Ein DNS-Catch-all leitet jeden Hostnamen
dorthin um, die Captive-Erkennung von iOS, macOS und Android springt also von selbst an. Auf
der Seite gibt es eine Liste der gefundenen Netze, dazu Felder für SSID, Passwort und optional
den Hostnamen. Nach dem Speichern verbindet sie sich. Dabei wechselt der AP auf den Kanal des
Heimnetzes, das Captive-Portal-Fenster schließt sich deshalb meist von selbst. Steht die
Verbindung, geht der AP nach 30 s aus. `/setup` ist auch aus dem LAN erreichbar.

**Gespeichertes WLAN nicht erreichbar:** Die Bridge versucht endlos, sich zu verbinden:
Auto-Reconnect des Treibers plus eigene Versuche alle 10 s, der Abstand wächst bis 60 s
(`wifi retry <s>`, 20–3600 s). Nach **3 min ohne Verbindung** geht zusätzlich der Setup-AP an
(AP+STA). Die Versuche laufen weiter, auch wenn ein Gerät am AP hängt. Steht die Verbindung
30 s, geht der AP wieder aus. Nach 10 min ohne Verbindung startet die Bridge neu, hängt jemand
am AP, erst nach 30 min. Nach jedem Reconnect kündigt sie `tvcec.local` per mDNS neu an. Das Log
zeigt `ev wifi disconnected reason=<n>` (ESP-IDF-Grundcode, z. B. 200 Beacon-Timeout, 201 AP
nicht gefunden, 15 Handshake-Timeout), `ev wifi retry …` und `ev wifi fallback-ap …`.

Bei schwachem Empfang (Abbrüche mit reason=200, Beacon-Timeout) lässt sich die Sendeleistung
senken: `wifi txpower 8.5|11|15|default` (dBm, im NVS gespeichert; Standard 19,5 dBm). Manche
Lolin-Minis verbinden mit weniger Leistung stabiler.
`wifi ap` erzwingt den AP für 10 min, `wifi off` schaltet WLAN und AP ab.

**Watchdogs:** Task-Watchdog auf der Hauptschleife (30 s ohne Lebenszeichen → Neustart; der
Interrupt-Watchdog von ESP-IDF ist ohnehin aktiv). Netz-Watchdog: Bei bestehender Verbindung
pingt die Bridge jede Minute das Gateway. Nach 5 min ohne Antwort baut sie das WLAN neu auf,
nach 10 min startet sie neu (`ev netwatch …`). Er greift erst nach dem ersten erfolgreichen
Ping, ein Router ohne Ping-Antwort löst also nichts aus. Fällt der freie Heap unter 16 KB,
startet sie ebenfalls neu. Nach jedem Reconnect kündigt sie `tvcec.local` per mDNS neu an. Das Log zeigt
`ev wifi disconnected reason=<n>` (ESP-IDF-Grundcode, z. B. 200 Beacon-Timeout, 201 AP nicht
gefunden, 15 Handshake-Timeout) und `ev wifi retry …`. Den Setup-AP gibt es nur ohne
gespeichertes WLAN, nach „Speichern“ auf `/setup` (10 min, falls das Passwort falsch war) und über
die Recovery-Wege unten. Er läuft dann parallel zum STA-Betrieb (AP+STA), die
Verbindungsversuche laufen weiter. `wifi ap` erzwingt ihn, `wifi off` schaltet WLAN und AP ab.

**Setup-AP erzwingen (ohne USB):** Für 10 min, auch wenn das WLAN steht, etwa um auf ein
anderes Netz umzuziehen:

- 3× kurz hintereinander Strom weg und wieder an (echte Einschaltvorgänge, keine Brownouts; jeder Boot unter 10 s Laufzeit; nach 10 s
  Laufzeit wird der Zähler gelöscht), oder
- GPIO0 (BOOT-Taste am S2 mini) im laufenden Betrieb 3 s gegen GND halten (nicht beim Reset,
  sonst startet der ROM-Bootloader), oder
- `wifi ap` per USB bzw. `curl -X POST --data 'wifi ap' http://tvcec.local/api/cmd`.

Per USB geht es weiterhin so:

```bash
tvctl wifi ssid MeinWLAN
tvctl wifi psk 'geheim'
tvctl wifi                        # Status, IP
tvctl hostname tvcec              # mDNS-Name, Standard tvcec(.local)
```

Danach gibt es drei Wege für Updates:

- **GitHub-Release:** Web-UI „Firmware-Update“ → „Nach Update suchen“ / „Installieren“, oder
  per curl (siehe unten)
- **ArduinoOTA:** `pio run -e ota -t upload`
- **Browser:** auf `http://tvcec.local/` unter „Firmware-Update“ die Datei `.pio/build/usb/firmware.bin` hochladen
- **curl:** `curl -F firmware=@.pio/build/usb/firmware.bin http://tvcec.local/api/update`

Das Partitionsschema hat zwei App-Slots à 1,25 MB (Firmware ca. 1,15 MB). Bricht ein Update ab,
bootet der alte Slot.

**Update vom GitHub-Release:** Die Pipeline (`.github/workflows/build.yml`) baut bei jedem Push
und hängt bei einem Tag `v*` an das Release `firmware.bin`, `version.txt` und `SHA256SUMS`. Die
Firmware lädt `https://github.com/SaulGoodman1337/esp32-s2-mini-cec-bridge/releases/latest/download/version.txt`,
vergleicht mit der eigenen Version (`fw=` in `status`) und holt bei einer neueren Version
`firmware.bin` (Redirect auf das Asset wird verfolgt), flasht sie und startet neu. Fortschritt
und Fehler stehen im Log (`ev ota github …`).

```bash
curl -s http://tvcec.local/api/ota | jq -r .reply          # ok ota current=v0.2.0 latest=v0.2.1 update=1
curl -s -X POST http://tvcec.local/api/ota/update          # nur wenn neuer
curl -s -X POST "http://tvcec.local/api/ota/update?force"  # neuestes Release in jedem Fall
```

Release bauen: Versionsnummer in `VERSION` hochzählen und auf `main` pushen. Gibt es den Tag
`v<VERSION>` noch nicht, baut die Pipeline, legt Tag und Release an (alternativ einen Tag `v*`
pushen). TLS läuft ohne Zertifikatsprüfung
(robust gegen Zertifikatswechsel bei GitHub, aber kein Schutz gegen jemanden im eigenen Netz).
Lokale Builds ohne Tag heißen nach `git describe` (z. B. `v0.2.0-3-gabc1234`) und zählen als
die Version des letzten Tags.

**Sicherheit:** Es gibt keine Authentifizierung. Jeder im LAN kann über die API den TV
steuern, die Konfiguration ändern und per Web-Update oder ArduinoOTA neue Firmware flashen.
Eine fremde Webseite im Browser kann außerdem per `fetch` (Simple Request, no-cors) Befehle an
`http://tvcec.local/api/...` absetzen, auch wenn sie die Antwort nicht lesen darf. Für ein
privates Netz ist das so gewollt. Wer mehr braucht, setzt die Bridge in ein eigenes VLAN. `tvctl wifi off` schaltet das WLAN komplett ab.

### Textprotokoll (USB und `POST /api/cmd`)

Eine Zeile pro Befehl. Die Antwort besteht aus optionalen Detailzeilen `# …` und zum Schluss
genau einer Zeile `ok …` oder `err …`. Asynchron kommen `rx …` (empfangener Frame, dekodiert),
`tx …` (eigene Frames, Standard an, `echo 0` schaltet ab) und `ev …` (Ereignisse wie `ev standby from 0`,
`ev key vol-up press`, `ev active-source 0`, `ev wifi connected …`).

| Befehl | Wirkung |
|---|---|
| `on` | Image View On an den TV, danach Active Source (TV an, Eingang umschalten) |
| `ivo` / `as` / `inactive` | einzeln: Image View On / Active Source / Inactive Source |
| `standby [all]` (`off`) | TV bzw. alle Geräte in Standby |
| `power` | Power-Status des TVs (`on`, `standby`, `to-on`, `to-standby`) |
| `tvinfo [la]` | Power, CEC-Version, Vendor-ID, OSD-Name, Menüsprache, Physical Address, Features (2.0), aktive Quelle, Audio-System (Lautstärke/Mute, System Audio Mode), falls vorhanden |
| `scan` | alle logischen Adressen 0–14 pollen, gefundene Geräte abfragen |
| `probe [la] [all]` | unterstützte Opcodes ermitteln (siehe unten), Ergebnis auch in `/probe-<la>.txt` |
| `key <name\|hex> [la]` | Fernbedienungstaste (User Control Pressed/Released), `keys` listet alle 90 Codes |
| `send <opcode> [la [hex…]]` | beliebigen Opcode senden; Name oder Hex, `ops` listet alle |
| `ask <opcode> [la [hex…]]` | senden und auf Antwort oder Feature Abort warten |
| `tx <hex>` | Rohframe inklusive Header, z. B. `tx 40:04` |
| `learn <name> [sek] [la]` | nächste Frames mitschneiden und als Makro speichern |
| `macro list\|show <n>\|del <n>` | Makros verwalten |
| `macro save <n> <frame>[,<frame>\|,wait <ms>]…` | Makro von Hand anlegen |
| `play <name> [as-me]` | Makro abspielen; `as-me` setzt den Initiator auf die eigene Adresse |
| `log [n]` | letzte Meldungen aus dem Ringpuffer (128 Zeilen) |
| `pa [a.b.c.d]` | Physical Address (setzt tvcecd automatisch aus der EDID) |
| `name [text]` / `vendor [hex6]` | OSD-Name (max. 14 Zeichen) / eigene Vendor-ID |
| `poll` / `echo 0\|1` | logische Adresse neu belegen / eigene Frames ausgeben |
| `wifi …` / `hostname …` | Netzwerk, siehe oben |
| `ota` / `ota update [force]` | GitHub-Release prüfen / installieren (danach Neustart) |
| `pwrbtn [ms]` | NUC-Power-Taster (nur mit `PWRBTN_GPIO`) |
| `status` / `version` / `reboot` | Zustand inkl. Bus-Statistik und WLAN |

Logische Adressen nimmt die Firmware als Zahl oder Name an: `tv`, `recorder1`, `tuner1`,
`playback1`, `audio`, …, `broadcast`.

### REST-API

Alle Endpunkte liefern JSON: `{"ok":…, "reply":"ok …", "data":{key:value…}, "lines":[…]}`.
`data` enthält alle `key=value`-Paare aus den Detailzeilen, z. B. bei `tvinfo`
`power`, `cec-version`, `vendor-id`, `osd-name`, `menu-language`, `physical-address`.

```bash
B=http://tvcec.local
curl -X POST $B/api/on
curl -X POST $B/api/standby
curl $B/api/power
curl $B/api/tvinfo | jq .data
curl -X POST "$B/api/key?name=vol-up"
curl -X POST --data 'send give-osd-name 0' $B/api/cmd
curl -X POST --data 'tx 40:44:41' $B/api/cmd
curl "$B/api/log?since=0"            # Ereignisse; "next" als since für den nächsten Abruf
```

| Pfad | Befehl |
|---|---|
| `/api/cmd` | beliebiger Befehl im Body (`--data`, text/plain oder form-urlencoded) oder als `cmd=` |
| `/api/status`, `/api/on`, `/api/standby`, `/api/as`, `/api/ivo`, `/api/inactive`, `/api/power` | gleichnamiger Befehl |
| `/api/tvinfo?la=0`, `/api/scan`, `/api/probe?la=0&all` | Abfragen |
| `/api/key?name=…&la=0`, `/api/play?name=…`, `/api/learn?name=…&sec=10` | Tasten, Makros |
| `/api/macros`, `/api/ops`, `/api/keys` | Listen |
| `/api/log?since=N` | Ereignis-Ringpuffer |
| `/api/update` | Firmware-Upload (multipart, Feld `firmware`) |
| `/api/ota`, `/api/ota/update[?force]` | Update vom neuesten GitHub-Release prüfen / installieren |

HTTP-Status: 200 bei `ok`, 400 bei Syntaxfehlern, 502 bei einem
CEC-Fehler (NACK, keine Antwort).

### Fernbedienung ohne AirPlay-Session (`idle`)

Ist die Bridge an HDMI1 per CEC angemeldet, leitet der Vestel-TV Fernbedienungstasten an sie
weiter, auch die Menü-Taste (`04:44:0A`). Das passiert selbst dann, wenn sie per Inactive
Source die Quelle abgegeben hat. Was die Bridge außerhalb einer Session damit macht, legt
`idle` fest (gespeichert im NVS):

| Modus | Verhalten |
|---|---|
| `hide` (Standard) | logische Adresse 10 s nach Session-Ende freigeben; Polls des TV bekommen kein ACK, der TV sieht kein Gerät und behält seine Tasten. `on`/`as` melden die Bridge wieder an |
| `abort [grund]` | Adresse halten, jede Taste mit Feature Abort `44` beantworten (Grund 0 unrecognized, 4 refused) |
| `bounce` | Adresse halten, jede Taste als `40:44:xx` + `40:45` an den TV zurückschicken |
| `grab` | altes Verhalten, Tasten werden nur geloggt |

Der Hook schickt bei `disconnect` ein `inactive`. Tasten an den TV senden: `key menu|setup|exit|ok|up|down|left|right|source`.

### Keepalive gegen den Auto-Off des TV (`keepalive`)

Solange die Bridge Active Source ist (vom Hook-Event `client` bis `disconnect`), schickt sie alle
n Minuten einen Frame an den TV, damit dessen Abschalt-Timer während einer AirPlay-Session nicht
abläuft. Außerhalb einer Session bleibt der Auto-Off unberührt. Standard: alle 20 min `4F:82:10:00`
(Active Source erneut). Das Initiator-Nibble des Frames ersetzt die Bridge durch ihre eigene LA.

```
keepalive                      # Stand
keepalive 20 4F:82:10:00       # Intervall in min und Frame
keepalive 10 40:04             # Alternative: Image View On
keepalive off
```

### Was kann der TV? (probe, learn)

`probe 0` schickt jede Abfrage aus dem CEC-1.4/2.0-Satz an den TV und wertet die Antwort aus:

- `supported reply …`: Der TV antwortet, die dekodierte Antwort steht dabei.
- `recognized feature-abort=refused|not-in-correct-mode|…`: Der TV kennt den Opcode, lehnt ihn gerade aber ab.
- `unsupported feature-abort=unrecognized-opcode`: Der TV kennt den Opcode nicht.
- `unknown acked-no-reply`: Der Frame wurde bestätigt, aber nicht beantwortet. Das ist bei
  billigen TVs häufig und kann „ignoriert“ oder „ausgeführt ohne Antwort“ bedeuten.

`probe 0 all` testet zusätzlich alle Status- und Antwort-Opcodes, die keine Wirkung haben.
Opcodes mit Seiteneffekt (Standby, Umschalten, Aufnahme, Timer, ARC, Tasten …) probt die
Firmware nie automatisch. Die testet man gezielt mit `ask <opcode> 0 [operanden]`.

Herstellerspezifische Frames (Vestel/JVC: `vendor-command` 0x89, `vendor-command-with-id`
0xA0, `vendor-remote-button-*` 0x8A/0x8B) beantwortet die Firmware nicht mit Feature Abort,
sondern schneidet sie nur mit. Vorgehen:

1. `learn tv-menu 15`, dann innerhalb von 15 s an der TV-Fernbedienung die Aktion auslösen
   (z. B. Taste bei aktiver CEC-Quelle, Menüpunkt „Gerätesteuerung“).
2. Die Firmware speichert die Frames unter `tv-menu` (LittleFS, überlebt Updates).
3. `macro show tv-menu` zeigt sie. Bei Bedarf mit `macro save` umbauen: Header-Byte = Initiator
   und Ziel als Nibbles, `wait 200` für Pausen.
4. `play tv-menu` sendet die Frames unverändert, `play tv-menu as-me` mit der eigenen Adresse
   als Initiator.

Mit `echo 1` und `log` bzw. `tvctl events` sieht man den ganzen Busverkehr inklusive der
eigenen Frames.

## HID-Fuzzer (`hid-fuzz/`): TV-Menü ohne Fernbedienung öffnen

Eigene Firmware, die den S2 mini am **USB-Port des TVs** als Tastatur plus Consumer Control
(Multimedia-Tasten) anmeldet. Sie sendet nacheinander alle Tastatur-Usages (0x04–0xE7),
Modifier-Kombinationen (Ctrl/Alt/GUI/Shift + Enter/Esc/M/Home/F1–F12 …) und alle
Consumer-Usages (0x001–0x29C). Die wahrscheinlichsten Kandidaten kommen zuerst: Menu 0x40,
Menu Pick/Up/Down/Left/Right/Escape 0x41–0x46, AC Home 0x223, AC Back 0x224, AC Properties
0x209, Input 0x1BB, Tastatur-Menu 0x76, Application 0x65. Lautstärke/Mute und Power/Sleep
sind ausgenommen, lassen sich aber einzeln senden. Etwa 1000 Codes, bei 1,5 s also rund 25 min.

**Flashen**, eine der drei Varianten:
- aus der laufenden CEC-Firmware heraus: `hid-fuzz.bin` vom Release in der Web-UI unter
  „Firmware-Update“ hochladen bzw. `curl -F firmware=@hid-fuzz.bin http://tvcec.local/api/update`.
  Das gespeicherte WLAN bleibt erhalten.
- per USB am Rechner (BOOT halten, RST tippen): `esptool.py --chip esp32s2 write_flash 0x0 hid-fuzz-merged.bin`.
  Das löscht das NVS, die Bedienung läuft dann über den AP.
- `pio run -d hid-fuzz -e usb -t upload`

**Anschließen:** Den S2 mini vorher **vom NUC trennen**, also VBUS (5Vsby) und D+/D− vom
internen Header abziehen. Sonst speisen sich zwei 5-V-Quellen gegenseitig, und zwei USB-Hosts
hängen an denselben Datenleitungen. Dann per USB-C an den TV-USB stecken, der TV versorgt ihn.

**Bedienung:** `http://hidfuzz.local/` bzw. die IP aus dem Router. Ohne bekanntes WLAN (oder
nach 20 s ohne Verbindung) spannt er den AP `hidfuzz-XXXX` auf, Passwort `hidfuzz123`,
Adresse `http://192.168.4.1/`. Die Seite hat Start/Pause, Zurück/Nochmal/Weiter, zeigt den
aktuellen Code groß an und hat ein Intervall, „Springe zu #“, Einzelcode senden und das Log.
**„Treffer!“** merkt sich den zuletzt gesendeten Code und die zwei davor, falls der TV verzögert
reagiert. Mit „Zurück“/„Nochmal“ grenzt man dann den Code ein. Der Fortschritt steht im NVS:
Schaltet ein Code den TV und damit den USB-Strom ab, geht es nach dem Einschalten mit dem
nächsten Code weiter.

**Zurück zur CEC-Bridge:** `firmware.bin` über die HID-Fuzz-Seite („Firmware“) hochladen, oder
`firmware-merged.bin` per esptool schreiben.

## Host (Proxmox) und LXC

Gefeuert wird CEC immer vom ESP auf der HDMI-Leitung des NUC. Der NUC selbst hat keinen
CEC-Controller, Linux kann die Leitung also nicht direkt treiben. USB oder WLAN sind nur der
Befehlskanal von UxPlay zum ESP. Der Hook (`uxplay-cec-hook`) nimmt bevorzugt USB über
`tvcecd` und fällt auf HTTP im WLAN zurück.

**Nur WLAN (ohne USB, ohne Bind-Mount):** im UxPlay-LXC

```bash
getent hosts tvcec.local                       # muss die IP der Bridge liefern
cd host && ./install-lxc.sh                    # Bridge-Adresse: tvcec.local
/usr/local/bin/uxplay-cec-hook client test     # TV geht an und schaltet auf den NUC
systemctl restart uxplay
```

`.local` löst über mDNS auf. avahi-daemon läuft im LXC für AirPlay ohnehin, für die
Namensauflösung braucht es zusätzlich `libnss-mdns` (`hosts: … mdns4_minimal …` in
`/etc/nsswitch.conf`). Alternativ die IP mitgeben (`./install-lxc.sh 192.168.151.21`) oder in
`/etc/default/uxplay-cec-hook` unter `TVCEC_HOSTS` eintragen, dort steht auch `STANDBY_AFTER`.

**USB über tvcecd:**

```bash
# auf pve03
cd host && ./install-host.sh
tvctl status
journalctl -u tvcecd -f
```

`tvcecd` findet den ESP automatisch über `/dev/tvcec` (udev-Regel, Espressif-VID 303a) oder
sucht nach einem passenden `ttyACM*`. Er verbindet sich nach einem Reset oder Abziehen neu und
liest die **Physical Address aus der EDID** von `HDMI-A-1`, nämlich aus dem HDMI-Vendor-Block in
`/sys/class/drm/card0-HDMI-A-1/edid`. Bei Änderung oder nach einem ESP-Neustart überträgt er sie
an den ESP. Die Firmware braucht sie für Active Source, ohne sie schaltet der TV nicht auf den
richtigen Eingang. Mit `--pa 1.0.0.0` lässt sie sich fest vorgeben.

Eigene Befehle des Daemons: `standby-in <s>` (Standby nach Ablauf, `on`/`as` brechen ab),
`cancel`, `events` (Live-Stream) und `daemon-status`.

**LXC anbinden:** Die Datei `/etc/pve/lxc/<vmid>.conf` auf dem Host um diese Zeile ergänzen:

```
lxc.mount.entry: /run/tvcec mnt/tvcec none bind,create=dir 0 0
```

`/run/tvcec` legt tmpfiles.d früh beim Boot an, also vor den Containern. Der Daemon erzeugt
darin `tvcec.sock` (0666) und das FIFO `cmd` (0622), damit kommt auch der unprivilegierte
Container-Root heran. Im Container liegt das Verzeichnis unter `/mnt/tvcec`, weil systemd im
Container `/run` mit einem eigenen tmpfs überdeckt. Danach im LXC:

```bash
cd host && ./install-lxc.sh
systemctl restart uxplay
```

## UxPlay-Anbindung

Option im Fork [SaulGoodman1337/UxPlay](https://github.com/SaulGoodman1337/UxPlay):

```
-hook fn   Run executable fn on events (async, in order):
           "client <name> <model> <deviceID>", "video-start", "video-stop", "disconnect"
```

- `client` kommt, sobald ein Client zugelassen ist und den Stream aufbaut (RTSP SETUP), also
  beim Auswählen des Empfängers und nicht schon beim Öffnen des AirPlay-Menüs.
- `video-start`/`video-stop` kommen mit Start und Ende des Mirror-Videostroms.
- `disconnect` kommt, wenn der letzte Client getrennt ist.

Die Aufrufe laufen in einem eigenen Worker-Thread, strikt nacheinander und mit 15 s Timeout.
Ein langsamer TV blockiert UxPlay also nie.

`uxplay-cec-hook` macht bei `client` ein `on` (Image View On + Active Source), bei
`video-start` ein `as` (falls jemand zwischendurch die Quelle gewechselt hat) und bei
`disconnect` optional einen Standby-Timer (`STANDBY_AFTER` in `/etc/default/uxplay-cec-hook`,
Standard 0 = aus, damit das Wartebild sichtbar bleibt). Ein neuer Client bricht den Timer ab.
Transport: zuerst `tvctl` über den Socket von tvcecd (USB), sonst `curl`/`wget` an
`http://<TVCEC_HOSTS>/api/cmd`, zuletzt das FIFO von tvcecd. Jeder Aufruf landet mit
Ergebnis im Journal von `uxplay.service` (`uxplay-cec-hook: on -> 192.168.151.21: ok on`).

Im UxPlay-Fork hängt `contrib/lxc/systemd/uxplay.service.d/source-build.conf` `$UXPLAY_EXTRA_ARGS` an den
ExecStart an. `host/systemd/uxplay-cec.conf` setzt ihn auf `-hook /usr/local/bin/uxplay-cec-hook`.
Ohne diese Drop-in-Datei bleibt die Variable leer und UxPlay läuft wie vorher.

## Inbetriebnahme und Test

1. **CEC am TV einschalten.** Bei Vestel-Geräten (JVC LT-32V4200) liegt die Option meist unter
   *Einstellungen → Sonstiges/Weitere Einstellungen → CEC* bzw. *CEC-Unterstützung*. Dort auch
   *CEC Auto Power On* aktivieren, sonst ignoriert der TV „Image View On“ im Standby.
2. Pin 3 messen (ca. 3,3 V), ESP verdrahten, Firmware per USB flashen.
3. `tvctl status` sollte `line=high` und `la=4` zeigen. `ev la 4` heißt: Adresse belegt.
   `la=15` mit `la-poll-failed` heißt: Bus tot (Verdrahtung, CEC am TV aus).
4. `tvctl scan` muss mindestens `la=0 role=tv …` finden.
5. `tvctl tvinfo` liefert Power-Status, Vendor, OSD-Name usw.
6. `tvctl off`, dann nach ein paar Sekunden `tvctl on`. Der TV muss angehen und auf HDMI 1 schalten.
7. Mit dem iPhone verbinden. Im Journal des LXC steht `hook: … client done`, der TV springt auf den NUC.
8. `tvctl probe 0 all > tv-probe.txt` für die Liste der unterstützten Befehle.

| Symptom | Ursache |
|---|---|
| `line=low`, `ev line-stuck-low` | Kurzschluss gegen GND, falscher Pin, TV stromlos ohne Pull-up |
| `la-poll-failed … line-error` | Störungen, Pegel prüfen, 1-kΩ-Widerstand zu groß |
| alles `nack` | TV-CEC aus, falscher Header-Pin, keine gemeinsame Masse |
| TV geht an, schaltet aber nicht um | falsche Physical Address: `tvctl pa`, EDID mit `tvctl daemon-status` prüfen |
| `rxerr` steigt stetig | Leitung zu lang oder gestört, Masseführung prüfen |

## Technik

- **Timing** nach HDMI 1.4b, CEC-Teil Kap. 5: Startbit 3,7 ms low / 4,5 ms gesamt, Datenbit
  2,4 ms, logisch 1 = 0,6 ms low, logisch 0 = 1,5 ms low, Abtastpunkt 1,05 ms. Der Empfang
  toleriert großzügiger (1-Bit 0,25–1,05 ms, 0-Bit bis 2,05 ms, Startbit 3,4–4,1 ms).
- **Empfang:** Ein GPIO-Interrupt auf beide Flanken klassifiziert jede Low-Phase. Ist der ESP
  Ziel, zieht derselbe Interrupt in der ACK-Bitzeit sofort auf Low, und ein Hardware-Timer
  lässt nach 1,5 ms los. Broadcasts werden nicht abgelehnt (ACK-Bit 1).
- **Senden:** Zustandsmaschine im Interrupt von Timergruppe 0. Vor jedem Frame wartet sie die
  Signalfreizeit ab (5 Bitperioden als neuer Initiator, 7 nach eigenem Frame, 3 bei
  Wiederholung). Sie macht bis zu 2 Wiederholungen bei NACK und tastet jedes eigene 1-Bit ab:
  Ist die Leitung low, ist im Header die **Arbitrierung** verloren, sonst ist es ein
  Leitungsfehler. Liegt die fallende Flanke eines anderen Initiators bis 250 µs vor dem eigenen
  Bitbeginn, synchronisiert sich die Firmware darauf, wie es CEC-Controller in Hardware tun.
- **Warum Hardware-Timer:** Der WLAN-Task (Priorität 23) liegt über dem `esp_timer`-Task (22).
  Mit `esp_timer` hätte WLAN-Last das Bit-Timing um Hunderte µs verschoben. GPIO- und
  Timer-ISR laufen jetzt auf Level 3 und komplett im IRAM. Sie laufen damit auch während
  Flash-Schreibzugriffen (OTA, LittleFS) weiter.
- **Logische Adresse:** Polling auf 4, 8 und 11 (Playback 1–3), danach Report Physical Address.
  Ohne Antwort am Bus bleibt die Adresse 15, und die Firmware versucht es alle 30 s erneut.
- **Spec-Pflichten:** Die Firmware beantwortet Give Physical Address, Give OSD Name, Give Device
  Power Status, Give Device Vendor ID, Get CEC Version, Menu Request, Give Deck Status, Request
  Active Source und Set Stream Path. Unbekannte direkt adressierte Opcodes beantwortet sie mit
  Feature Abort (unrecognized), Abort mit Feature Abort (refused).

**Test ohne Hardware:** `make -C firmware/test run` übersetzt den Bustreiber
für den PC. Er läuft gegen eine simulierte Leitung mit TV-Modell und prüft Polling (ACK/NACK),
Directed- und Broadcast-Frames, ACK-Erzeugung, 16-Byte-Frames, das Ignorieren fremder Frames
und Arbitrierung bei gleichzeitigem Start, und zwar mit 0, 50 und 150 µs Interrupt-Latenz.
