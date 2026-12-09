// Firmware-Update vom neuesten GitHub-Release.
//
// Die Release-Pipeline (.github/workflows/build.yml) hängt an jedes Release
// firmware.bin und version.txt. GitHub leitet
//   https://github.com/<repo>/releases/latest/download/<datei>
// auf das Asset des neuesten Releases um (github.com -> objects.githubusercontent.com),
// dem Redirect wird gefolgt. Keine Authentifizierung, das Repo ist öffentlich.
//
// TLS ohne Zertifikatsprüfung (setInsecure): einfach und robust gegen
// Zertifikatswechsel bei GitHub, dafür ohne Schutz gegen einen Angreifer im
// eigenen Netz. Geflasht wird nur ein Image mit Bridge-Kennung (image_marker.h).

#include <Arduino.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <stdarg.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "app.h"
#include "image_marker.h"

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif
#ifndef OTA_REPO
#define OTA_REPO "SaulGoodman1337/esp32-s2-mini-cec-bridge"
#endif

namespace {

const char *kBase = "https://github.com/" OTA_REPO "/releases/latest/download/";

bool g_update_pending = false;
String g_latest;  // zuletzt gesehene Release-Version

// Ergebnis des letzten Update-Versuchs, auch über Neustarts (NVS "ota"/"last"):
// sichtbar in "ota" und /api/ota, damit ein Fehlschlag nicht nur im Log-Ring steht.
String ota_last() {
  Preferences p;
  p.begin("ota", true);
  String s = p.getString("last", "");
  p.end();
  return s;
}

void ota_result(const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  emit("ev ota github %s", buf);
  Preferences p;
  p.begin("ota", false);
  p.putString("last", buf);
  p.end();
}

// "v1.2.3" bzw. "1.2.3" (Rest wie "-4-gabcdef" wird ignoriert)
bool parse_ver(const String &s, int v[3]) {
  const char *p = s.c_str();
  if (*p == 'v' || *p == 'V') ++p;
  return sscanf(p, "%d.%d.%d", &v[0], &v[1], &v[2]) == 3;
}

// true, wenn `remote` neuer ist als die laufende Version. Eine lokale Version,
// die keine Versionsnummer ist ("dev", Commit-Hash), gilt als älter.
bool is_newer(const String &remote) {
  int r[3], l[3];
  if (!parse_ver(remote, r)) return false;
  if (!parse_ver(FW_VERSION, l)) return true;
  for (int i = 0; i < 3; ++i)
    if (r[i] != l[i]) return r[i] > l[i];
  return false;
}

String fetch_latest(String &err) {
  WiFiClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  http.setUserAgent("tvcec-ota/" FW_VERSION);
  if (!http.begin(tls, String(kBase) + "version.txt")) {
    err = "begin";
    return "";
  }
  int code = http.GET();
  String v;
  if (code == 200) {
    v = http.getString();
    v.trim();
    if (v.length() > 40 || v.indexOf(' ') >= 0) {
      err = "bad-version-txt";
      v = "";
    }
  } else {
    err = code < 0 ? http.errorToString(code) : String("http-") + code;
  }
  http.end();
  return v;
}

// Lädt firmware.bin vom neuesten Release und flasht es. Angenommen wird nur ein
// Image mit der Bridge-Kennung (image_marker.h); alles andere wird verworfen,
// bevor die Boot-Partition umgestellt wird.
void run_update() {
  delay(200);  // HTTP-Antwort auf "ota update" ist schon raus
  emit("ev ota github start %s -> %s", FW_VERSION, g_latest.length() ? g_latest.c_str() : "latest");
  WiFiClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  http.setUserAgent("tvcec-ota/" FW_VERSION);
  if (!http.begin(tls, String(kBase) + "firmware.bin")) return ota_result("error begin");
  int code = http.GET();
  if (code != 200) {
    ota_result("error %s", code < 0 ? http.errorToString(code).c_str() : (String("http-") + code).c_str());
    return http.end();
  }
  int len = http.getSize();
  if (len <= 0 || !Update.begin(len, U_FLASH)) {
    ota_result("error size=%d %s", len, Update.errorString());
    return http.end();
  }
  WiFiClient *in = http.getStreamPtr();
  ImageMarker marker;
  marker.reset();
  static uint8_t buf[2048];
  int got = 0, last_pct = -1;
  uint32_t last_data = millis();
  while (got < len) {
    size_t av = in->available();
    if (!av) {
      if (!http.connected() || millis() - last_data > 15000) break;
      app_pump();
      delay(2);
      continue;
    }
    int n = in->readBytes(buf, av < sizeof(buf) ? av : sizeof(buf));
    if (n <= 0) continue;
    last_data = millis();
    marker.feed(buf, n);
    if (Update.write(buf, n) != (size_t)n) break;
    got += n;
    int pct = (int)((int64_t)got * 100 / len);
    if (pct / 10 != last_pct / 10) {
      last_pct = pct;
      emit("ev ota github progress %d%%", pct);
    }
    app_pump();  // CEC-Empfang weiter bedienen
  }
  http.end();
  if (got != len) {
    Update.abort();
    return ota_result("error abgebrochen bei %d/%d Bytes %s", got, len, Update.errorString());
  }
  if (!marker.bridge()) {
    Update.abort();
    return ota_result("error kein Bridge-Image (Kennung: %s), nichts geflasht", marker.kind());
  }
  if (!Update.end()) return ota_result("error %s", Update.errorString());
  ota_result("done %d Bytes, reboot", got);
  delay(500);
  ESP.restart();
}

}  // namespace

const char *fw_version() { return FW_VERSION; }

bool ghota_command(const char *cmd, const char *arg, Print &out) {
  if (strcmp(cmd, "ota")) return false;
  String a(arg);
  a.trim();
  if (a.length() && a != "update" && a != "update force")
    return out.println("err ota [update [force]]"), true;
  if (WiFi.status() != WL_CONNECTED) return out.println("err ota no-wifi"), true;
  bool force = a == "update force";
  String err;
  String latest = fetch_latest(err);
  if (!latest.length() && !force) return out.printf("err ota check-failed %s\n", err.c_str()), true;
  g_latest = latest;
  bool newer = latest.length() && is_newer(latest);
  if (!a.length()) {
    out.printf("ok ota current=%s latest=%s update=%d last=\"%s\"\n", FW_VERSION, latest.c_str(), newer, ota_last().c_str());
    return true;
  }
  if (!newer && !force) {
    out.printf("ok ota current=%s latest=%s up-to-date\n", FW_VERSION, latest.c_str());
    return true;
  }
  // Erst antworten, dann im Loop laden und flashen (danach Neustart)
  g_update_pending = true;
  out.printf("ok ota updating current=%s latest=%s\n", FW_VERSION, latest.length() ? latest.c_str() : "?");
  return true;
}

void ghota_loop() {
  if (!g_update_pending) return;
  g_update_pending = false;
  run_update();
}
