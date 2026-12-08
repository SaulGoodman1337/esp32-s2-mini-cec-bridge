// Schnittstelle zwischen CEC-Anwendung (main.cpp) und Netzwerkteil (net.cpp).
#pragma once
#include <Arduino.h>

// Führt eine Befehlszeile aus. Antwortzeilen ("# ..." Details, zuletzt "ok ..."
// oder "err ...") gehen nach `out`; asynchrone Meldungen weiter über emit().
void app_command(const char *line, Print &out);

// Asynchrone Meldung ("ev ...", "rx ..."): USB-Seriell + Ringpuffer für die Web-API.
void emit(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Ringpuffer ab Sequenznummer `since` als JSON: {"next":N,"lines":[...]}.
void app_log_json(uint32_t since, String &out);

// CEC während blockierender Netzwerkaktionen weiter bedienen.
void app_pump();

// Netzwerk (WLAN, OTA, Web)
void net_begin();
void net_loop();
// Behandelt wifi/hostname/net-Befehle; false = nicht zuständig.
bool net_command(const char *cmd, const char *arg, Print &out);
void net_status(Print &out);  // " wifi=... ip=..." an die Statuszeile anhängen
// Setup-AP für `ms` erzwingen (Recovery), auch wenn das WLAN verbunden ist
void net_force_ap(uint32_t ms);

// Firmware-Version (FW_VERSION aus dem Build, sonst "dev")
const char *fw_version();
// Update vom neuesten GitHub-Release: Befehl "ota [update [force]]"
bool ghota_command(const char *cmd, const char *arg, Print &out);
void ghota_loop();
