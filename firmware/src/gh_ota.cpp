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
// eigenen Netz. Das Image prüft Update.end() nur auf Format und Länge.

#include <Arduino.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#include "app.h"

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

void run_update() {
  delay(200);  // HTTP-Antwort auf "ota update" ist schon raus
  emit("ev ota github start %s -> %s", FW_VERSION, g_latest.length() ? g_latest.c_str() : "latest");
  WiFiClientSecure tls;
  tls.setInsecure();
  httpUpdate.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(false);
  static int last_pct;
  last_pct = -1;
  httpUpdate.onProgress([](int cur, int total) {
    app_pump();  // CEC-Empfang weiter bedienen
    int pct = total > 0 ? (int)((int64_t)cur * 100 / total) : 0;
    if (pct / 10 != last_pct / 10) {
      last_pct = pct;
      emit("ev ota github progress %d%%", pct);
    }
  });
  t_httpUpdate_return r = httpUpdate.update(tls, String(kBase) + "firmware.bin", FW_VERSION);
  if (r == HTTP_UPDATE_OK) {
    emit("ev ota github done, reboot");
    delay(500);
    ESP.restart();
  }
  emit("ev ota github error %d %s", httpUpdate.getLastError(), httpUpdate.getLastErrorString().c_str());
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
    out.printf("ok ota current=%s latest=%s update=%d\n", FW_VERSION, latest.c_str(), newer);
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
