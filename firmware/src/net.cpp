// WLAN, OTA-Update und Web-/REST-Schnittstelle der CEC-Bridge.
//
// Keine Authentifizierung: API, Web-UI, Web-Update und ArduinoOTA sind für jeden
// im LAN offen. Gedacht für ein privates Netz; wer mehr braucht, setzt die Bridge
// in ein eigenes VLAN.
//
// Ohne WLAN-Konfiguration, oder wenn die Verbindung länger ausfällt, spannt die
// Bridge einen eigenen AP "tvcec-setup-XXXX" auf (WPA2, Passwort per "wifi appsk",
// Standard "tvcec-setup"). Ein DNS-Catch-all leitet jeden Hostnamen auf
// 192.168.4.1 um (Captive Portal), dort liegt das Formular /setup.

#include <Arduino.h>
#include <ArduinoOTA.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <esp_wifi.h>
#include <Preferences.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <lwip/ip_addr.h>
#include <ping/ping_sock.h>

#include "app.h"
#include "image_marker.h"
#include "web_ui.h"

namespace {

Preferences np;
WebServer server(80);
String g_ssid, g_psk, g_host;
bool g_enabled = false;
bool g_was_connected = false;
bool g_ota_started = false;
bool g_upload_ok = false;
ImageMarker g_upload_marker;
String g_upload_err;
bool g_server_started = false;

// AP-Fallback / Captive Portal
DNSServer dns;
String g_ap_ssid, g_ap_psk;
bool g_ap_active = false;
bool g_ever_connected = false;
uint32_t g_sta_since = 0;       // seit wann ohne Verbindung (ms)
uint32_t g_connected_at = 0;
uint32_t g_attempt_at = 0;      // letzter eigener STA-Verbindungsversuch
uint32_t g_backoff_ms = 10000;  // Abstand der Versuche, wächst bis g_retry_every_ms
volatile uint8_t g_disc_reason = 0;  // Grund der letzten Trennung (WiFi-Event)
uint32_t g_ap_forced_until = 0;      // Recovery: AP bis dahin anlassen
uint32_t g_pending_connect_at = 0;  // nach /setup/save verzögert verbinden
const IPAddress kApIp(192, 168, 4, 1);
// Mit gespeicherten Zugangsdaten versucht die Bridge endlos, ins WLAN zu kommen.
// Klappt das 3 min lang nicht, geht zusätzlich der Setup-AP an (AP+STA): die
// STA-Versuche laufen weiter, auch wenn ein Gerät am AP hängt, und sobald die
// Verbindung steht, geht der AP nach 30 s wieder aus. Ohne Zugangsdaten läuft
// nur der AP; Recovery (3x Strom, GPIO0, "wifi ap", /setup/save) erzwingt ihn 10 min.
uint32_t g_retry_every_ms = 60000;               // max. Abstand der Versuche ("wifi retry <s>")
constexpr uint32_t kAutoApMs = 3UL * 60 * 1000;         // so lange ohne WLAN -> Setup-AP dazu
constexpr uint32_t kRestartAfterMs = 10UL * 60 * 1000;  // so lange ohne WLAN -> Neustart
constexpr uint32_t kRestartBusyMs = 30UL * 60 * 1000;   // dto., wenn jemand am AP hängt

// Netz-Watchdog: Gateway jede Minute pingen. Kommt 5 min keine Antwort, WLAN neu
// aufbauen, nach 10 min Neustart. Greift erst nach dem ersten erfolgreichen Ping,
// damit ein Router ohne Ping-Antwort keine Neustartschleife auslöst.
volatile bool g_ping_running = false, g_ping_done = false;
volatile uint32_t g_ping_replies = 0;
uint32_t g_ping_at = 0, g_net_ok_at = 0, g_net_kick_at = 0;
bool g_ping_ever_ok = false;
constexpr uint32_t kPingEveryMs = 60000, kNetKickMs = 5UL * 60 * 1000, kNetRebootMs = 10UL * 60 * 1000;
constexpr uint32_t kMinFreeHeap = 16000;

class StringPrint : public Print {
 public:
  String s;
  size_t write(uint8_t c) override {
    s += (char)c;
    return 1;
  }
  size_t write(const uint8_t *b, size_t n) override {
    s.concat((const char *)b, n);
    return n;
  }
};

void json_escape(String &out, const String &in) {
  for (size_t i = 0; i < in.length(); ++i) {
    char c = in[i];
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if ((uint8_t)c < 0x20) {
      char b[8];
      snprintf(b, sizeof(b), "\\u%04x", c);
      out += b;
    } else {
      out += c;
    }
  }
}

// "a=1 b=\"x y\" c=3" -> JSON-Felder anhängen
void kv_to_json(String &json, const String &text, bool &first) {
  size_t i = 0, n = text.length();
  while (i < n) {
    while (i < n && text[i] == ' ') ++i;
    size_t ks = i;
    while (i < n && text[i] != '=' && text[i] != ' ') ++i;
    if (i >= n || text[i] != '=') {
      while (i < n && text[i] != ' ') ++i;
      continue;
    }
    String key = text.substring(ks, i);
    ++i;
    String val;
    if (i < n && text[i] == '"') {
      size_t e = text.indexOf('"', i + 1);
      if (e == (size_t)-1) e = n;
      val = text.substring(i + 1, e);
      i = e + 1;
    } else {
      size_t vs = i;
      while (i < n && text[i] != ' ') ++i;
      val = text.substring(vs, i);
    }
    if (!key.length()) continue;
    json += first ? "\"" : ",\"";
    first = false;
    json_escape(json, key);
    json += "\":\"";
    json_escape(json, val);
    json += '"';
  }
}

// Führt einen Befehl aus und liefert
// {"ok":bool,"reply":"ok ...","data":{k:v...},"lines":["...",...]}
String run_json(const String &cmd, int &http_code) {
  StringPrint sp;
  app_command(cmd.c_str(), sp);
  String json = "{\"ok\":", lines = "[", data = "{", reply;
  bool first_line = true, first_kv = true;
  int start = 0;
  while (start < (int)sp.s.length()) {
    int nl = sp.s.indexOf('\n', start);
    if (nl < 0) nl = sp.s.length();
    String l = sp.s.substring(start, nl);
    l.trim();
    start = nl + 1;
    if (!l.length()) continue;
    if (l.startsWith("# ")) {
      String body = l.substring(2);
      if (!first_line) lines += ',';
      first_line = false;
      lines += '"';
      json_escape(lines, body);
      lines += '"';
      kv_to_json(data, body, first_kv);
    } else {
      reply = l;
    }
  }
  bool ok = reply.startsWith("ok");
  int sp1 = reply.indexOf(' ');
  if (sp1 > 0) kv_to_json(data, reply.substring(sp1 + 1), first_kv);
  json += ok ? "true" : "false";
  json += ",\"reply\":\"";
  json_escape(json, reply);
  json += "\",\"data\":" + data + "},\"lines\":" + lines + "]}";
  http_code = ok ? 200 : (reply.length() ? 502 : 500);
  if (reply.startsWith("err unknown-command") || reply.indexOf("bad-") > 0) http_code = 400;
  return json;
}

void send_cmd(const String &cmd) {
  int code;
  String j = run_json(cmd, code);
  server.send(code, "application/json", j);
}

// Sockets (WebServer) erst öffnen, wenn WiFi.mode() den TCP/IP-Stack gestartet
// hat, sonst lwIP-Assert "Invalid mbox" und Reboot.
void ensure_server() {
  if (g_server_started) return;
  server.begin();
  g_server_started = true;
}

// Sendeleistung in 0,25 dBm (NVS "txp", 0 = Treiber-Standard 19,5 dBm). Manche
// Lolin-Minis verbinden mit weniger Leistung stabiler (Antennen-Matching).
uint8_t g_txp = 0;
void apply_txpower() {
  if (g_txp) WiFi.setTxPower((wifi_power_t)g_txp);
}

void start_ap() {
  if (g_ap_active) return;
  WiFi.mode(WIFI_AP_STA);  // STA bleibt an und verbindet weiter (AP folgt dessen Kanal)
  WiFi.softAPConfig(kApIp, kApIp, IPAddress(255, 255, 255, 0));
  if (!WiFi.softAP(g_ap_ssid.c_str(), g_ap_psk.c_str())) {
    emit("ev wifi ap-failed");
    return;
  }
  apply_txpower();
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", kApIp);
  g_ap_active = true;
  ensure_server();
  emit("ev wifi ap %s ip=%s", g_ap_ssid.c_str(), kApIp.toString().c_str());
}

void stop_ap() {
  if (!g_ap_active) return;
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  g_ap_active = false;
  emit("ev wifi ap-off");
}

void sta_begin() {
  WiFi.setHostname(g_host.c_str());
  WiFi.setSleep(false);  // schnellere Antworten; Strom ist über 5Vsby genug da
  WiFi.begin(g_ssid.c_str(), g_psk.c_str());
  apply_txpower();
}

void wifi_connect() {
  if (WiFi.getMode() != WIFI_OFF) WiFi.disconnect(false);  // getMode() ist vor dem Start sicher
  g_was_connected = false;
  if (!g_enabled) {
    if (g_ap_active) {
      dns.stop();
      g_ap_active = false;
    }
    WiFi.mode(WIFI_OFF);
    return;
  }
  if (!g_ssid.length()) {
    start_ap();
    return;
  }
  WiFi.mode(g_ap_active ? WIFI_AP_STA : WIFI_STA);
  WiFi.setAutoReconnect(true);
  sta_begin();
  g_attempt_at = millis();
  g_backoff_ms = 10000;
  g_sta_since = millis();
  emit("ev wifi connecting %s", g_ssid.c_str());
}

// Scan schlägt im ESP-IDF fehl (WIFI_SCAN_FAILED), solange der STA gerade
// verbindet. Dann den Verbindungsversuch kurz abbrechen, scannen und sofort
// neu verbinden.
int wifi_scan() {
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks();
  if (n < 0 && WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(false);
    delay(100);
    n = WiFi.scanNetworks();
    if (g_enabled && g_ssid.length()) {
      sta_begin();
      g_attempt_at = millis();
    }
  }
  emit("ev wifi scan %d", n);
  return n;
}

bool from_ap() { return g_ap_active && server.client().localIP() == kApIp; }

// Captive Portal: fremde Hostnamen über den AP auf das Setup umlenken
bool captive_redirect() {
  if (!from_ap()) return false;
  String host = server.hostHeader();
  if (host == kApIp.toString() || host.startsWith(g_host + ".")) return false;
  server.sendHeader("Location", String("http://") + kApIp.toString() + "/setup", true);
  server.send(302, "text/plain", "");
  return true;
}

void ota_begin() {
  ArduinoOTA.setHostname(g_host.c_str());
  ArduinoOTA.setRebootOnSuccess(true);
  ArduinoOTA.onStart([]() { emit("ev ota start %s", ArduinoOTA.getCommand() == U_FLASH ? "firmware" : "filesystem"); });
  ArduinoOTA.onEnd([]() { emit("ev ota done"); });
  ArduinoOTA.onError([](ota_error_t e) { emit("ev ota error %u", (unsigned)e); });
  ArduinoOTA.begin();  // startet auch mDNS (<host>.local)
  MDNS.addService("http", "tcp", 80);
  g_ota_started = true;
}

const char *wifi_state() {
  if (!g_enabled) return "off";
  if (g_ap_active && WiFi.status() != WL_CONNECTED) return "ap";
  if (!g_ssid.length()) return "unconfigured";
  switch (WiFi.status()) {
    case WL_CONNECTED: return "connected";
    case WL_NO_SSID_AVAIL: return "no-ssid";
    case WL_CONNECT_FAILED: return "auth-failed";
    default: return "connecting";
  }
}

void setup_routes() {

  server.on("/", HTTP_GET, []() {
    if (captive_redirect()) return;
    if (from_ap() && !g_ever_connected && WiFi.status() != WL_CONNECTED) {
      server.sendHeader("Location", "/setup", true);
      return server.send(302, "text/plain", "");
    }
    server.send_P(200, "text/html; charset=utf-8", kWebUi);
  });

  // ---- WLAN-Setup ----
  server.on("/setup", HTTP_GET, []() {
    server.send_P(200, "text/html; charset=utf-8", kSetupUi);
  });
  server.on("/setup/scan", HTTP_GET, []() {
    int n = wifi_scan();  // ~2 s; AP-Clients merken davon kaum etwas
    String j = "[";
    for (int i = 0; i < n; ++i) {
      if (i) j += ',';
      j += "{\"ssid\":\"";
      json_escape(j, WiFi.SSID(i));
      j += "\",\"rssi\":" + String(WiFi.RSSI(i)) + ",\"open\":" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
    }
    j += "]";
    WiFi.scanDelete();
    server.send(200, "application/json", j);
  });
  server.on("/setup/save", HTTP_POST, []() {
    String ssid = server.arg("ssid"), psk = server.arg("psk"), host = server.arg("hostname");
    ssid.trim();
    host.trim();
    if (!ssid.length() || ssid.length() > 32 || psk.length() > 64 || (psk.length() && psk.length() < 8))
      return server.send(400, "application/json", "{\"ok\":false,\"reply\":\"err ssid/psk ungültig (PSK 8..64 Zeichen oder leer)\"}");
    g_ssid = ssid;
    g_psk = psk;
    g_enabled = true;
    np.putString("ssid", g_ssid);
    np.putString("psk", g_psk);
    np.putBool("en", true);
    if (host.length()) {
      g_host = host;
      np.putString("host", g_host);
    }
    // Antwort zuerst ausliefern, dann verbinden (AP bleibt dabei an)
    String j = "{\"ok\":true,\"reply\":\"ok saved\",\"host\":\"";
    json_escape(j, g_host);
    j += "\"}";
    server.send(200, "application/json", j);
    // Verbunden wird über /setup/connect (die Seite ruft es direkt danach auf)
    emit("ev wifi setup saved ssid=%s", g_ssid.c_str());
  });
  server.on("/setup/connect", HTTP_POST, []() {
    if (!g_ssid.length()) return server.send(400, "application/json", "{\"ok\":false,\"reply\":\"err keine SSID\"}");
    server.send(200, "application/json", "{\"ok\":true,\"reply\":\"ok connecting\"}");
    g_pending_connect_at = millis() + 1500;
    g_ap_forced_until = millis() + 600000;  // AP noch 10 min, falls das Passwort falsch war
    emit("ev wifi setup connect ssid=%s", g_ssid.c_str());
  });
  // Aktueller Stand für die Setup-Seite
  server.on("/setup/info", HTTP_GET, []() {
    String j = "{\"ssid\":\"";
    json_escape(j, g_ssid);
    j += "\",\"host\":\"";
    json_escape(j, g_host);
    j += String("\",\"state\":\"") + wifi_state() + "\"}";
    server.send(200, "application/json", j);
  });
  server.on("/setup/state", HTTP_GET, []() {
    String j = String("{\"state\":\"") + wifi_state() + "\",\"ip\":\"" +
               (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("")) + "\"}";
    server.send(200, "application/json", j);
  });

  server.on("/api/cmd", HTTP_ANY, []() {
    // Befehl aus ?cmd=, aus einem text/plain-Body ("plain") oder aus einem
    // x-www-form-urlencoded-Body ohne "=" (curl --data 'tx 40:36'): den parst der
    // WebServer als einzelnes Argument mit dem Befehl als Name und leerem Wert.
    String c;
    if (server.hasArg("cmd"))
      c = server.arg("cmd");
    else if (server.hasArg("plain"))
      c = server.arg("plain");
    else if (server.args() == 1 && !server.arg(0).length())
      c = server.argName(0);
    c.trim();
    if (!c.length()) {
      return server.send(400, "application/json", "{\"ok\":false,\"reply\":\"err empty\",\"data\":{},\"lines\":[]}");
    }
    send_cmd(c);
  });

  // Kurzformen; Parameter optional per Query (?la=0, ?name=vol-up, ...)
  struct Simple {
    const char *path;
    const char *cmd;
  };
  static const Simple simple[] = {
      {"/api/status", "status"}, {"/api/on", "on"},         {"/api/standby", "standby"}, {"/api/as", "as"},
      {"/api/ivo", "ivo"},       {"/api/power", "power"},   {"/api/scan", "scan"},       {"/api/macros", "macro list"},
      {"/api/ops", "ops"},       {"/api/keys", "keys"},     {"/api/inactive", "inactive"},
  };
  for (const Simple &s : simple) {
    const char *cmd = s.cmd;
    server.on(s.path, HTTP_ANY, [cmd]() { send_cmd(cmd); });
  }
  server.on("/api/tvinfo", HTTP_ANY, []() { send_cmd("tvinfo " + (server.hasArg("la") ? server.arg("la") : String("0"))); });
  server.on("/api/probe", HTTP_ANY, []() {
    send_cmd("probe " + (server.hasArg("la") ? server.arg("la") : String("0")) + (server.hasArg("all") ? " all" : ""));
  });
  server.on("/api/key", HTTP_ANY, []() { send_cmd("key " + server.arg("name") + " " + (server.hasArg("la") ? server.arg("la") : String("0"))); });
  server.on("/api/play", HTTP_ANY, []() { send_cmd("play " + server.arg("name") + (server.hasArg("as-me") ? " as-me" : "")); });
  server.on("/api/learn", HTTP_ANY, []() {
    send_cmd("learn " + server.arg("name") + " " + (server.hasArg("sec") ? server.arg("sec") : String("10")));
  });
  server.on("/api/ota", HTTP_ANY, []() { send_cmd("ota"); });
  server.on("/api/ota/update", HTTP_ANY, []() { send_cmd(server.hasArg("force") ? "ota update force" : "ota update"); });
  server.on("/api/log", HTTP_GET, []() {
    String j;
    app_log_json(server.hasArg("since") ? strtoul(server.arg("since").c_str(), nullptr, 10) : 0, j);
    server.send(200, "application/json", j);
  });

  // Firmware-Upload (multipart/form-data, Feld "firmware"); danach Neustart
  server.on(
      "/api/update", HTTP_POST,
      []() {
        if (g_upload_ok) {
          server.send(200, "application/json", "{\"ok\":true,\"reply\":\"ok update rebooting\"}");
          emit("ev ota done web");
          delay(500);
          ESP.restart();
        } else {
          server.send(500, "application/json",
                      String("{\"ok\":false,\"reply\":\"err update ") + (g_upload_err.length() ? g_upload_err : String(Update.errorString())) + "\"}");
        }
      },
      []() {
        HTTPUpload &up = server.upload();
        if (up.status == UPLOAD_FILE_START) {
          g_upload_ok = false;
          g_upload_err = "";
          g_upload_marker.reset();
          emit("ev ota start web %s", up.filename.c_str());
          Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH);
        } else if (up.status == UPLOAD_FILE_WRITE) {
          g_upload_marker.feed(up.buf, up.currentSize);
          if (Update.isRunning()) Update.write(up.buf, up.currentSize);
          app_pump();
        } else if (up.status == UPLOAD_FILE_END) {
          // Nur Images dieses Repos (Bridge oder HID-Fuzzer) annehmen
          if (!g_upload_marker.any()) {
            Update.abort();
            g_upload_err = "kein Image dieses Projekts (Kennung fehlt), nichts geflasht";
          } else {
            g_upload_ok = Update.end(true);
            emit("ev ota web image=%s ok=%d", g_upload_marker.kind(), g_upload_ok);
          }
        } else if (up.status == UPLOAD_FILE_ABORTED) {
          if (Update.isRunning()) Update.abort();
        }
      });

  // Captive-Portal-Erkennung der Betriebssysteme (generate_204, hotspot-detect ...)
  // landet hier und wird über den AP auf /setup umgeleitet
  server.onNotFound([]() {
    if (captive_redirect()) return;
    if (from_ap()) {
      server.sendHeader("Location", "/setup", true);
      return server.send(302, "text/plain", "");
    }
    server.send(404, "application/json", "{\"ok\":false,\"reply\":\"err not-found\",\"data\":{},\"lines\":[]}");
  });
}

}  // namespace

void net_begin() {
  np.begin("cecnet", false);
  g_ssid = np.getString("ssid", "");
  g_psk = np.getString("psk", "");
  g_enabled = np.getBool("en", true);
  g_host = np.getString("host", "tvcec");
  g_ap_psk = np.getString("appsk", "tvcec-setup");
  g_retry_every_ms = np.getUInt("retry", 60) * 1000;
  g_txp = np.getUChar("txp", 0);
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char apn[24];
  snprintf(apn, sizeof(apn), "tvcec-setup-%02X%02X", mac[4], mac[5]);
  g_ap_ssid = apn;
  np.remove("token");  // Altlast aus Versionen mit Token
  // DHCP-Hostname: muss vor dem ersten WiFi.mode() stehen, sonst meldet sich der
  // ESP beim Router als "esp32s2-XXXXXX" und der Name taucht nicht im DNS auf
  WiFi.setHostname(g_host.c_str());
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) { g_disc_reason = info.wifi_sta_disconnected.reason; },
               ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  setup_routes();  // server.begin() erst nach der ersten WLAN-Verbindung
  wifi_connect();
}

void ping_end(esp_ping_handle_t h, void *) {
  uint32_t rx = 0;
  esp_ping_get_profile(h, ESP_PING_PROF_REPLY, &rx, sizeof(rx));
  esp_ping_delete_session(h);
  g_ping_replies = rx;
  g_ping_done = true;
  g_ping_running = false;
}

void ping_gateway() {
  IPAddress gw = WiFi.gatewayIP();
  if (gw == IPAddress(0, 0, 0, 0)) return;
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  IP_ADDR4(&cfg.target_addr, gw[0], gw[1], gw[2], gw[3]);
  cfg.count = 3;
  cfg.interval_ms = 500;
  cfg.timeout_ms = 1000;
  esp_ping_callbacks_t cbs = {};
  cbs.on_ping_end = ping_end;
  esp_ping_handle_t h;
  if (esp_ping_new_session(&cfg, &cbs, &h) != ESP_OK) return;
  g_ping_running = true;
  if (esp_ping_start(h) != ESP_OK) {
    esp_ping_delete_session(h);
    g_ping_running = false;
  }
}

// Netz-Watchdog, Heap-Wächter (läuft nur mit Verbindung)
void net_watchdog(uint32_t now) {
  if (g_ping_done) {
    g_ping_done = false;
    if (g_ping_replies > 0) {
      if (!g_ping_ever_ok) emit("ev netwatch aktiv (Gateway antwortet auf Ping)");
      g_ping_ever_ok = true;
      g_net_ok_at = now;
    }
  }
  if (!g_ping_running && now - g_ping_at >= kPingEveryMs) {
    g_ping_at = now;
    ping_gateway();
  }
  if (g_ping_ever_ok) {
    uint32_t dead = now - g_net_ok_at;
    if (dead > kNetRebootMs) {
      emit("ev netwatch gateway %lus ohne Antwort, reboot", (unsigned long)(dead / 1000));
      delay(200);
      ESP.restart();
    } else if (dead > kNetKickMs && now - g_net_kick_at > kNetKickMs) {
      g_net_kick_at = now;
      emit("ev netwatch gateway %lus ohne Antwort, WLAN neu", (unsigned long)(dead / 1000));
      wifi_connect();
    }
  }
}

// mDNS nach jedem Reconnect neu starten: Der Responder hängt am alten
// Interface-Zustand und kündigt sonst tvcec.local nicht wieder an.
void mdns_restart() {
  MDNS.end();
  if (!MDNS.begin(g_host.c_str())) return emit("ev mdns failed");
  MDNS.enableArduino(3232, false);
  MDNS.addService("http", "tcp", 80);
}

void net_loop() {
  uint32_t now = millis();
  bool connected = g_enabled && WiFi.status() == WL_CONNECTED;
  if (connected && !g_was_connected) {
    emit("ev wifi connected ip=%s rssi=%d ch=%d host=%s.local", WiFi.localIP().toString().c_str(), WiFi.RSSI(),
         WiFi.channel(), g_host.c_str());
    ensure_server();
    if (!g_ota_started)
      ota_begin();  // startet auch mDNS
    else
      mdns_restart();
    g_ever_connected = true;
    g_connected_at = now;
    g_backoff_ms = 10000;
    g_net_ok_at = now;  // Schonfrist für den Netz-Watchdog
  } else if (!connected && g_was_connected) {
    emit("ev wifi disconnected reason=%u", g_disc_reason);
    g_sta_since = now;
    g_attempt_at = now;
  }
  g_was_connected = connected;

  if (g_pending_connect_at && (int32_t)(now - g_pending_connect_at) >= 0) {
    g_pending_connect_at = 0;
    wifi_connect();
  }

  if (g_enabled && g_ssid.length()) {
    if (!connected) {
      // Endlos neu versuchen: zusätzlich zum Auto-Reconnect des Treibers, der nach
      // manchen Fehlern (Auth-Timeout, AP weg) aufgibt. Abstand 10 s, wächst bis
      // g_retry_every_ms.
      if (now - g_attempt_at >= g_backoff_ms) {
        emit("ev wifi retry %s (status=%d, offline %lus)", g_ssid.c_str(), (int)WiFi.status(),
             (unsigned long)((now - g_sta_since) / 1000));
        WiFi.disconnect(false);
        sta_begin();
        g_attempt_at = now;
        g_backoff_ms = g_backoff_ms * 2 > g_retry_every_ms ? g_retry_every_ms : g_backoff_ms * 2;
      }
      if (!g_ap_active && now - g_sta_since > kAutoApMs) {
        emit("ev wifi fallback-ap (seit %lus keine Verbindung zu %s, STA versucht weiter)",
             (unsigned long)((now - g_sta_since) / 1000), g_ssid.c_str());
        start_ap();
      }
      // Letztes Mittel: lange ohne WLAN -> Neustart (WLAN-Treiber frisch). Nicht
      // während eines Recovery-/Setup-Fensters; hängt jemand am AP, erst nach 30 min.
      uint32_t limit = (g_ap_active && WiFi.softAPgetStationNum() > 0) ? kRestartBusyMs : kRestartAfterMs;
      if (now - g_sta_since > limit && (int32_t)(now - g_ap_forced_until) >= 0) {
        emit("ev wifi offline %lus, reboot", (unsigned long)((now - g_sta_since) / 1000));
        delay(200);
        ESP.restart();
      }
    }
    if (connected) net_watchdog(now);
    // AP abbauen, sobald die Verbindung 30 s steht (Setup-Seite zeigt so noch die
    // neue IP) und kein Recovery-Fenster läuft.
    if (g_ap_active && connected && now - g_connected_at > 30000 && (int32_t)(now - g_ap_forced_until) >= 0)
      stop_ap();
  }

  static uint32_t heap_check = 0;
  if (now - heap_check > 10000) {
    heap_check = now;
    if (ESP.getFreeHeap() < kMinFreeHeap) {
      emit("ev heap %u frei, reboot", (unsigned)ESP.getFreeHeap());
      delay(200);
      ESP.restart();
    }
  }

  if (g_ap_active) dns.processNextRequest();
  if (g_server_started) server.handleClient();
  if (g_ota_started) ArduinoOTA.handle();
  ghota_loop();
}

void net_force_ap(uint32_t ms) {
  if (!g_enabled) {
    g_enabled = true;  // Recovery schaltet WLAN wieder ein (nicht gespeichert)
  }
  g_ap_forced_until = millis() + ms;
  start_ap();
  emit("ev wifi recovery-ap %s for %lus", g_ap_ssid.c_str(), (unsigned long)(ms / 1000));
}

void net_status(Print &out) {
  out.printf(" wifi=%s", wifi_state());
  if (g_ap_active) out.printf(" ap=%s", g_ap_ssid.c_str());
  if (g_enabled && WiFi.status() == WL_CONNECTED)
    out.printf(" ip=%s rssi=%d host=%s.local", WiFi.localIP().toString().c_str(), WiFi.RSSI(), g_host.c_str());
}

bool net_command(const char *cmd, const char *arg, Print &out) {
  if (ghota_command(cmd, arg, out)) return true;
  String a(arg);
  a.trim();
  if (!strcmp(cmd, "wifi")) {
    if (a.startsWith("ssid ")) {
      g_ssid = a.substring(5);
      np.putString("ssid", g_ssid);
      wifi_connect();
    } else if (a.startsWith("psk ")) {
      g_psk = a.substring(4);
      np.putString("psk", g_psk);
      wifi_connect();
    } else if (a == "on" || a == "off") {
      g_enabled = a == "on";
      np.putBool("en", g_enabled);
      wifi_connect();
    } else if (a == "reconnect") {
      wifi_connect();
    } else if (a.startsWith("retry")) {
      if (a.length() > 5) {
        long sec = a.substring(6).toInt();
        if (sec < 20 || sec > 3600) return out.println("err wifi retry 20..3600 s"), true;
        g_retry_every_ms = sec * 1000;
        np.putUInt("retry", sec);
      }
      out.printf("ok wifi retry %lus\n", (unsigned long)(g_retry_every_ms / 1000));
      return true;
    } else if (a.startsWith("txpower")) {
      if (a.length() > 7) {
        String v = a.substring(8);
        v.trim();
        if (v == "default" || v == "19.5") {
          g_txp = 0;
        } else {
          float dbm = v.toFloat();
          if (dbm < 2 || dbm > 19.5) return out.println("err wifi txpower 2..19.5 dBm | default"), true;
          g_txp = (uint8_t)(dbm * 4 + 0.5f);
        }
        np.putUChar("txp", g_txp);
        if (g_txp) apply_txpower();
        else if (WiFi.getMode() != WIFI_OFF) WiFi.setTxPower(WIFI_POWER_19_5dBm);
      }
      int8_t cur = 0;
      esp_wifi_get_max_tx_power(&cur);
      out.printf("ok wifi txpower set=%s actual=%.2fdBm\n", g_txp ? String(g_txp / 4.0f, 2).c_str() : "default", cur / 4.0f);
      return true;
    } else if (a == "ap") {
      net_force_ap(600000);
    } else if (a.startsWith("appsk ")) {
      String pw = a.substring(6);
      if (pw.length() < 8 || pw.length() > 63) return out.println("err wifi appsk 8..63 Zeichen"), true;
      g_ap_psk = pw;
      np.putString("appsk", g_ap_psk);
      out.println("ok wifi appsk gesetzt (wirksam beim nächsten AP-Start)");
      return true;
    } else if (a == "scan") {
      int n = wifi_scan();
      for (int i = 0; i < n; ++i) out.printf("# ssid=\"%s\" rssi=%d ch=%d\n", WiFi.SSID(i).c_str(), WiFi.RSSI(i), WiFi.channel(i));
      WiFi.scanDelete();
      out.printf("ok wifi scan %d\n", n < 0 ? 0 : n);
      return true;
    } else if (a.length()) {
      out.println("err wifi ssid <s>|psk <p>|on|off|reconnect|scan|ap|appsk <pw>|retry <s>|txpower <dBm>");
      return true;
    }
    out.printf("ok wifi enabled=%d ssid=\"%s\" psk=%s state=%s ap=%s", g_enabled, g_ssid.c_str(),
               g_psk.length() ? "set" : "empty", wifi_state(), g_ap_active ? g_ap_ssid.c_str() : "off");
    if (g_enabled && WiFi.status() == WL_CONNECTED)
      out.printf(" ip=%s rssi=%d", WiFi.localIP().toString().c_str(), WiFi.RSSI());
    out.println();
    return true;
  }
  if (!strcmp(cmd, "hostname")) {
    if (a.length()) {
      g_host = a;
      np.putString("host", g_host);
      out.printf("ok hostname %s (wirksam nach reboot)\n", g_host.c_str());
    } else {
      out.printf("ok hostname %s\n", g_host.c_str());
    }
    return true;
  }
  return false;
}
