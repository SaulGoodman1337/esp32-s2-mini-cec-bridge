// HID-Fuzzer für den ESP32-S2 mini: meldet sich am TV-USB als Tastatur plus
// Consumer Control und sendet nacheinander Tastatur- und Consumer-Usages, bis
// der TV auf eine davon mit dem Menü (oder sonst etwas Sichtbarem) reagiert.
//
// Steuerung per Web-UI: http://hidfuzz.local/ bzw. die IP aus dem Router, ohne
// bekanntes WLAN über den AP "hidfuzz-XXXX" (Passwort hidfuzz123) unter
// http://192.168.4.1/. Das WLAN kommt aus dem NVS der CEC-Firmware (Namespace
// "cecnet"), bleibt also erhalten, wenn man diese Firmware per Web-Update
// darüberspielt.
//
// Lautstärke-Codes und Power/Sleep sind aus dem Durchlauf ausgenommen, lassen
// sich aber manuell senden. Der Fortschritt wird im NVS gespeichert: schaltet
// ein Code den TV (und damit die USB-Versorgung) ab, geht es nach dem
// Wiedereinschalten mit dem nächsten Code weiter.

#include <Arduino.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <USB.h>
#include <USBHIDConsumerControl.h>
#include <USBHIDKeyboard.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>

#include <vector>

#include "../../firmware/src/image_marker.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

namespace {

USBHIDKeyboard Keyboard;
USBHIDConsumerControl Consumer;
WebServer server(80);
Preferences prefs;

enum : uint8_t { KB = 0, CC = 1 };
struct Step {
  uint8_t type;
  uint8_t mod;
  uint16_t code;
};

std::vector<Step> g_seq;
size_t g_idx = 0;  // nächster zu sendender Schritt
bool g_running = false;
uint32_t g_interval = 1500, g_press_ms = 100, g_last_send = 0;
String g_current = "–";
bool g_upload_ok = false;
ImageMarker g_marker;
String g_upload_err;
bool g_ap = false;
uint32_t g_wifi_start = 0;

constexpr size_t kLogN = 60;
String g_log[kLogN];
uint32_t g_log_seq = 0;
std::vector<String> g_hits;
String g_recent[3];  // die letzten drei gesendeten Codes (für "Treffer")

struct Name {
  uint8_t type;
  uint16_t code;
  const char *name;
};
const Name kNames[] = {
    {CC, 0x040, "Menu"},          {CC, 0x041, "Menu Pick"},      {CC, 0x042, "Menu Up"},
    {CC, 0x043, "Menu Down"},     {CC, 0x044, "Menu Left"},      {CC, 0x045, "Menu Right"},
    {CC, 0x046, "Menu Escape"},   {CC, 0x047, "Menu Value Inc"}, {CC, 0x048, "Menu Value Dec"},
    {CC, 0x030, "Power"},         {CC, 0x032, "Sleep"},          {CC, 0x060, "Data On Screen"},
    {CC, 0x061, "Closed Caption"}, {CC, 0x069, "Red"},           {CC, 0x06A, "Green"},
    {CC, 0x06B, "Blue"},          {CC, 0x06C, "Yellow"},         {CC, 0x081, "Assign Selection"},
    {CC, 0x082, "Mode Step"},     {CC, 0x083, "Recall Last"},    {CC, 0x088, "Media Select TV"},
    {CC, 0x089, "Media Select WWW"}, {CC, 0x08D, "Media Select Program Guide"}, {CC, 0x09C, "Channel Inc"},
    {CC, 0x09D, "Channel Dec"},   {CC, 0x0B0, "Play"},           {CC, 0x0B1, "Pause"},
    {CC, 0x0B5, "Next Track"},    {CC, 0x0B6, "Prev Track"},     {CC, 0x0B7, "Stop"},
    {CC, 0x0CD, "Play/Pause"},    {CC, 0x0E2, "Mute"},           {CC, 0x0E9, "Volume Up"},
    {CC, 0x0EA, "Volume Down"},   {CC, 0x183, "AL Consumer Control Config"}, {CC, 0x194, "AL Local Browser"},
    {CC, 0x1BB, "Input (AL Select Task)"}, {CC, 0x209, "AC Properties"}, {CC, 0x221, "AC Search"},
    {CC, 0x223, "AC Home"},       {CC, 0x224, "AC Back"},        {CC, 0x225, "AC Forward"},
    {KB, 0x28, "Enter"},          {KB, 0x29, "Esc"},             {KB, 0x2A, "Backspace"},
    {KB, 0x2B, "Tab"},            {KB, 0x2C, "Space"},           {KB, 0x4A, "Home"},
    {KB, 0x4F, "Right"},          {KB, 0x50, "Left"},            {KB, 0x51, "Down"},
    {KB, 0x52, "Up"},             {KB, 0x65, "Application"},     {KB, 0x66, "Power"},
    {KB, 0x76, "Menu"},           {KB, 0x77, "Select"},          {KB, 0x7F, "Mute"},
    {KB, 0x80, "Volume Up"},      {KB, 0x81, "Volume Down"},
};

const char *name_of(uint8_t type, uint16_t code) {
  for (const Name &n : kNames)
    if (n.type == type && n.code == code) return n.name;
  if (type == KB && code >= 0x3A && code <= 0x45) {
    static char f[6];
    snprintf(f, sizeof(f), "F%u", code - 0x3A + 1);
    return f;
  }
  if (type == KB && code >= 0x04 && code <= 0x1D) {
    static char c[2];
    c[0] = 'A' + (code - 0x04);
    c[1] = 0;
    return c;
  }
  return "";
}

String label(const Step &s) {
  String m;
  if (s.mod & 0x01) m += "Ctrl+";
  if (s.mod & 0x02) m += "Shift+";
  if (s.mod & 0x04) m += "Alt+";
  if (s.mod & 0x08) m += "GUI+";
  char b[64];
  const char *n = name_of(s.type, s.code);
  if (s.type == KB)
    snprintf(b, sizeof(b), "KB %s0x%02X %s", m.c_str(), s.code, n);
  else
    snprintf(b, sizeof(b), "CC 0x%03X %s", s.code, n);
  String r(b);
  r.trim();
  return r;
}

bool excluded(uint8_t type, uint16_t code) {
  if (type == KB) return code == 0x66 || (code >= 0x7F && code <= 0x81);  // Power, Mute, Vol
  return code == 0xE2 || code == 0xE9 || code == 0xEA ||                  // Mute, Vol
         (code >= 0x30 && code <= 0x34);                                  // Power, Reset, Sleep
}

void add(uint8_t type, uint16_t code, uint8_t mod = 0) {
  if (mod == 0 && excluded(type, code)) return;
  for (const Step &s : g_seq)
    if (s.type == type && s.code == code && s.mod == mod) return;
  g_seq.push_back({type, mod, code});
}

void build_sequence() {
  // Wahrscheinlichste Kandidaten zuerst
  for (uint16_t c : {0x040, 0x041, 0x042, 0x043, 0x044, 0x045, 0x046, 0x223, 0x224, 0x209, 0x1BB}) add(CC, c);
  for (uint16_t c : {0x76, 0x65}) add(KB, c);
  // Alle Tastatur-Usages
  for (uint16_t c = 0x04; c <= 0xE7; ++c) add(KB, c);
  // Modifier-Kombinationen
  static const uint8_t mods[] = {0x01, 0x04, 0x08, 0x02, 0x05};  // Ctrl, Alt, GUI, Shift, Ctrl+Alt
  static const uint8_t keys[] = {0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x10, 0x0B, 0x16, 0x0C, 0x4A, 0x76, 0x65,
                                 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45};
  for (uint8_t m : mods)
    for (uint8_t k : keys) add(KB, k, m);
  // Alle Consumer-Usages
  for (uint16_t c = 0x001; c <= 0x29C; ++c) add(CC, c);
}

void logline(const String &s) {
  char t[16];
  snprintf(t, sizeof(t), "%7.1f ", millis() / 1000.0);
  g_log[g_log_seq % kLogN] = String(t) + s;
  g_log_seq++;
  Serial.println(s);
}

void send_step(const Step &s, const char *why) {
  if (s.type == KB) {
    KeyReport r = {s.mod, 0, {(uint8_t)s.code, 0, 0, 0, 0, 0}};
    Keyboard.sendReport(&r);
    delay(g_press_ms);
    KeyReport z = {0, 0, {0, 0, 0, 0, 0, 0}};
    Keyboard.sendReport(&z);
  } else {
    Consumer.press(s.code);
    delay(g_press_ms);
    Consumer.release();
  }
  g_current = label(s);
  g_recent[2] = g_recent[1];
  g_recent[1] = g_recent[0];
  g_recent[0] = g_current;
  g_last_send = millis();
  logline(String(why) + " " + g_current);
}

void send_index(size_t i, const char *why) {
  if (i >= g_seq.size()) return;
  char w[24];
  snprintf(w, sizeof(w), "%s #%u", why, (unsigned)i);
  send_step(g_seq[i], w);
  g_idx = i + 1;
  prefs.putUInt("idx", g_idx);
}

String esc(const String &in) {
  String o;
  for (char c : in) {
    if (c == '"' || c == '\\') o += '\\';
    if ((uint8_t)c >= 0x20) o += c;
  }
  return o;
}

void send_state() {
  String j = "{\"fw\":\"" FW_VERSION "\",\"running\":";
  j += g_running ? "true" : "false";
  j += ",\"idx\":" + String(g_idx) + ",\"total\":" + String(g_seq.size());
  j += ",\"interval\":" + String(g_interval) + ",\"current\":\"" + esc(g_current) + "\"";
  j += ",\"next\":\"" + (g_idx < g_seq.size() ? esc(label(g_seq[g_idx])) : String("Ende")) + "\"";
  j += ",\"usb\":";
  j += USB ? "true" : "false";
  j += ",\"hits\":[";
  for (size_t i = 0; i < g_hits.size(); ++i) j += (i ? ",\"" : "\"") + esc(g_hits[i]) + "\"";
  j += "],\"log\":[";
  uint32_t first = g_log_seq > kLogN ? g_log_seq - kLogN : 0;
  bool f = true;
  for (uint32_t s = g_log_seq; s-- > first;) {
    j += (f ? "\"" : ",\"") + esc(g_log[s % kLogN]) + "\"";
    f = false;
  }
  j += "]}";
  server.send(200, "application/json", j);
}

const char kPage[] PROGMEM = R"HTML(<!doctype html><html lang="de"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>HID-Fuzzer</title>
<style>body{margin:0;font:15px/1.4 system-ui,sans-serif;background:#111418;color:#e6e6e6}main{max-width:640px;margin:0 auto;padding:16px}
#cur{font-size:30px;font-weight:600;margin:8px 0;word-break:break-all}#meta{color:#8a9099}button,input,select{padding:9px 12px;border-radius:6px;border:1px solid #2a313a;background:#1b2027;color:#e6e6e6;font-size:15px;margin:3px 2px}
button.p{background:#3b82f6;border:0}button.h{background:#16a34a;border:0;font-size:18px}section{margin-top:14px}h2{font-size:15px;color:#8a9099;margin:0 0 4px}
pre{background:#0d1014;padding:8px;border-radius:6px;max-height:300px;overflow:auto;font-size:12px;margin:0}</style></head><body><main>
<div id="meta">…</div><div id="cur">–</div><div id="meta2" style="color:#8a9099"></div>
<section><button class="p" id="run" onclick="go('/api/toggle')">Start</button>
<button onclick="go('/api/prev')">◀ Zurück</button><button onclick="go('/api/repeat')">Nochmal</button><button onclick="go('/api/next')">Weiter ▶</button>
<button class="h" onclick="go('/api/hit')">Treffer!</button></section>
<section><h2>Einstellungen</h2>Intervall <input id="iv" type="number" min="300" step="100" style="width:90px"> ms <button onclick="go('/api/interval?ms='+iv.value)">Setzen</button>
Springe zu # <input id="gi" type="number" min="0" style="width:80px"> <button onclick="go('/api/goto?i='+gi.value)">Los</button> <button onclick="if(confirm('Von vorn?'))go('/api/goto?i=0')">Reset</button></section>
<section><h2>Einzelner Code</h2><select id="t"><option value="cc">Consumer</option><option value="kb">Tastatur</option></select>
Code <input id="c" placeholder="0x40" style="width:80px"> Modifier <input id="m" placeholder="0x00" style="width:70px"> <button onclick="go('/api/send?t='+t.value+'&code='+encodeURIComponent(c.value)+'&mod='+encodeURIComponent(m.value||'0'))">Senden</button></section>
<section><h2>Treffer (je die letzten 3 Codes vor dem Klick)</h2><pre id="hits"></pre></section>
<section><h2>Log</h2><pre id="log"></pre></section>
<section><h2>Firmware</h2><input type="file" id="fw" accept=".bin"><button onclick="upd()">Hochladen</button><span id="ups"></span></section>
</main><script>
const $=id=>document.getElementById(id);let ivSet=false;
async function go(p){try{await fetch(p,{method:'POST'})}catch(e){}st()}
async function st(){try{const j=await(await fetch('/api/state')).json();
$('cur').textContent=j.current;$('meta').textContent='#'+j.idx+' / '+j.total+(j.running?' · läuft':' · pausiert')+' · USB '+(j.usb?'verbunden':'nicht verbunden')+' · '+j.fw;
$('meta2').textContent='Als Nächstes: '+j.next;$('run').textContent=j.running?'Pause':'Start';
if(!ivSet){$('iv').value=j.interval;ivSet=true}
$('hits').textContent=j.hits.join('\n');$('log').textContent=j.log.join('\n')}catch(e){$('meta').textContent='keine Verbindung'}}
async function upd(){const f=$('fw').files[0];if(!f)return;$('ups').textContent=' lädt…';const fd=new FormData();fd.append('firmware',f);
try{const j=await(await fetch('/update',{method:'POST',body:fd})).json();$('ups').textContent=' '+j.reply}catch(e){$('ups').textContent=' Fehler: '+e}}
st();setInterval(st,700);
</script></body></html>)HTML";

void routes() {
  server.on("/", HTTP_GET, []() { server.send_P(200, "text/html; charset=utf-8", kPage); });
  server.on("/api/state", HTTP_GET, send_state);
  server.on("/api/toggle", HTTP_ANY, []() {
    g_running = !g_running && g_idx < g_seq.size();
    g_last_send = millis() - g_interval;  // sofort weiter
    logline(g_running ? "start" : "pause");
    send_state();
  });
  server.on("/api/next", HTTP_ANY, []() {
    g_running = false;
    send_index(g_idx, "next");
    send_state();
  });
  server.on("/api/prev", HTTP_ANY, []() {
    g_running = false;
    size_t i = g_idx >= 2 ? g_idx - 2 : 0;  // g_idx zeigt hinter den zuletzt gesendeten
    send_index(i, "prev");
    send_state();
  });
  server.on("/api/repeat", HTTP_ANY, []() {
    g_running = false;
    if (g_idx > 0) send_index(g_idx - 1, "repeat");
    send_state();
  });
  server.on("/api/goto", HTTP_ANY, []() {
    long i = server.arg("i").toInt();
    if (i >= 0 && (size_t)i <= g_seq.size()) {
      g_idx = i;
      prefs.putUInt("idx", g_idx);
      logline("goto #" + String(i));
    }
    send_state();
  });
  server.on("/api/interval", HTTP_ANY, []() {
    long ms = server.arg("ms").toInt();
    if (ms >= 300 && ms <= 60000) {
      g_interval = ms;
      prefs.putUInt("iv", g_interval);
    }
    send_state();
  });
  server.on("/api/send", HTTP_ANY, []() {
    Step s;
    s.type = server.arg("t") == "kb" ? KB : CC;
    s.code = strtoul(server.arg("code").c_str(), nullptr, 0);
    s.mod = strtoul(server.arg("mod").c_str(), nullptr, 0);
    if ((s.type == KB && s.code > 0xFF) || s.code > 0x3FF)
      return server.send(400, "application/json", "{\"reply\":\"err code\"}");
    g_running = false;
    send_step(s, "manual");
    send_state();
  });
  server.on("/api/hit", HTTP_ANY, []() {
    String h = g_recent[0] + "  |  davor: " + g_recent[1] + ", " + g_recent[2];
    g_hits.push_back(h);
    if (g_hits.size() > 30) g_hits.erase(g_hits.begin());
    g_running = false;
    logline("TREFFER: " + h);
    send_state();
  });
  server.on(
      "/update", HTTP_POST,
      []() {
        server.send(200, "application/json",
                    g_upload_ok ? "{\"reply\":\"ok, Neustart\"}"
                                : String("{\"reply\":\"err ") + (g_upload_err.length() ? g_upload_err : String(Update.errorString())) + "\"}");
        if (g_upload_ok) {
          delay(500);
          ESP.restart();
        }
      },
      []() {
        HTTPUpload &up = server.upload();
        if (up.status == UPLOAD_FILE_START) {
          g_running = false;
          g_upload_ok = false;
          g_upload_err = "";
          g_marker.reset();
          Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH);
        } else if (up.status == UPLOAD_FILE_WRITE) {
          g_marker.feed(up.buf, up.currentSize);
          if (Update.isRunning()) Update.write(up.buf, up.currentSize);
        } else if (up.status == UPLOAD_FILE_END) {
          if (!g_marker.any()) {  // nur Images dieses Repos (Bridge oder HID-Fuzzer)
            Update.abort();
            g_upload_err = "kein Image dieses Projekts, nichts geflasht";
          } else {
            g_upload_ok = Update.end(true);
            logline(String("Upload: ") + g_marker.kind() + (g_upload_ok ? " ok" : " fehlgeschlagen"));
          }
        } else if (up.status == UPLOAD_FILE_ABORTED) {
          if (Update.isRunning()) Update.abort();
        }
      });
  server.onNotFound([]() {
    if (g_ap) {  // Captive-Erkennung: auf die Seite umleiten
      server.sendHeader("Location", "http://192.168.4.1/", true);
      return server.send(302, "text/plain", "");
    }
    server.send(404, "text/plain", "not found");
  });
}

void start_ap() {
  if (g_ap) return;
  uint8_t mac[6];
  WiFi.macAddress(mac);
  char ssid[20];
  snprintf(ssid, sizeof(ssid), "hidfuzz-%02X%02X", mac[4], mac[5]);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(ssid, "hidfuzz123");
  g_ap = true;
  logline(String("AP ") + ssid + " (Passwort hidfuzz123), http://192.168.4.1/");
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Keyboard.begin();
  Consumer.begin();
  USB.productName("HID Keyboard");
  USB.manufacturerName("tvcec");
  USB.begin();

  prefs.begin("hidfuzz", false);
  g_interval = prefs.getUInt("iv", 1500);
  build_sequence();
  g_idx = prefs.getUInt("idx", 0);
  if (g_idx > g_seq.size()) g_idx = 0;

  Preferences net;  // WLAN aus der CEC-Firmware übernehmen
  net.begin("cecnet", true);
  String ssid = net.getString("ssid", ""), psk = net.getString("psk", "");
  net.end();

  WiFi.setHostname("hidfuzz");
  if (ssid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid.c_str(), psk.c_str());
    logline("WLAN " + ssid + " …");
  } else {
    start_ap();
  }
  g_wifi_start = millis();
  routes();
  server.begin();
  MDNS.begin("hidfuzz");
  MDNS.addService("http", "tcp", 80);
  logline(String(TVCEC_IMAGE_HIDFUZZ " " FW_VERSION));
  logline(String("bereit, ") + g_seq.size() + " Codes, Start bei #" + g_idx);
}

void loop() {
  static bool was_connected = false;
  bool connected = WiFi.status() == WL_CONNECTED;
  if (connected && !was_connected) logline("WLAN verbunden, http://" + WiFi.localIP().toString() + "/ bzw. http://hidfuzz.local/");
  was_connected = connected;
  if (!connected && !g_ap && millis() - g_wifi_start > 20000) start_ap();

  server.handleClient();

  if (g_running && millis() - g_last_send >= g_interval) {
    if (g_idx >= g_seq.size()) {
      g_running = false;
      logline("Ende der Liste");
    } else {
      send_index(g_idx, "auto");
    }
  }
  delay(2);
}
