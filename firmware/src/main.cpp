// UxPlay CEC-Bridge: ESP32-S2 als HDMI-CEC-Playback-Device.
//
// Steuerung über ein zeilenbasiertes Textprotokoll, wahlweise über USB-CDC
// (/dev/ttyACM*) oder HTTP (POST /api/cmd, siehe net.cpp). Antworten auf Befehle:
// optionale Detailzeilen "# ...", zuletzt genau eine Zeile "ok ..." oder
// "err ...". Asynchrone Meldungen: "rx ..." (empfangener Frame), "ev ..."
// (Ereignis). Befehlsübersicht: "help".

#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <stdarg.h>

#include "app.h"
#include "image_marker.h"
#include <esp_task_wdt.h>
#include "cec_bus.h"
#include "cec_names.h"

#ifndef CEC_GPIO
#define CEC_GPIO 5
#endif
#ifndef CEC_INTERNAL_PULLUP
#define CEC_INTERNAL_PULLUP 1
#endif
// Optional: GPIO, das über einen N-MOSFET POWER_SWITCH# des NUC (Front-Panel-
// Header Pin 6) nach GND zieht. -1 = deaktiviert. Aktiv high (MOSFET-Gate).
#ifndef PWRBTN_GPIO
#define PWRBTN_GPIO -1
#endif


// ---- CEC-Konstanten ---------------------------------------------------------
enum : uint8_t {
  LA_TV = 0x0,
  LA_AUDIO = 0x5,
  LA_BROADCAST = 0xF,
  DEVTYPE_PLAYBACK = 4,
  CEC_VERSION_1_4 = 0x05,
};

enum Opcode : uint8_t {
  OP_FEATURE_ABORT = 0x00,
  OP_IMAGE_VIEW_ON = 0x04,
  OP_GIVE_DECK_STATUS = 0x1A,
  OP_DECK_STATUS = 0x1B,
  OP_SET_MENU_LANGUAGE = 0x32,
  OP_STANDBY = 0x36,
  OP_USER_CONTROL_PRESSED = 0x44,
  OP_USER_CONTROL_RELEASED = 0x45,
  OP_GIVE_OSD_NAME = 0x46,
  OP_SET_OSD_NAME = 0x47,
  OP_REPORT_AUDIO_STATUS = 0x7A,
  OP_SYSTEM_AUDIO_MODE_STATUS = 0x7E,
  OP_ROUTING_CHANGE = 0x80,
  OP_ROUTING_INFORMATION = 0x81,
  OP_ACTIVE_SOURCE = 0x82,
  OP_GIVE_PHYSICAL_ADDRESS = 0x83,
  OP_REPORT_PHYSICAL_ADDRESS = 0x84,
  OP_REQUEST_ACTIVE_SOURCE = 0x85,
  OP_SET_STREAM_PATH = 0x86,
  OP_DEVICE_VENDOR_ID = 0x87,
  OP_VENDOR_COMMAND = 0x89,
  OP_VENDOR_REMOTE_DOWN = 0x8A,
  OP_VENDOR_REMOTE_UP = 0x8B,
  OP_GIVE_DEVICE_VENDOR_ID = 0x8C,
  OP_MENU_REQUEST = 0x8D,
  OP_MENU_STATUS = 0x8E,
  OP_GIVE_DEVICE_POWER_STATUS = 0x8F,
  OP_REPORT_POWER_STATUS = 0x90,
  OP_INACTIVE_SOURCE = 0x9D,
  OP_CEC_VERSION = 0x9E,
  OP_GET_CEC_VERSION = 0x9F,
  OP_VENDOR_COMMAND_WITH_ID = 0xA0,
  OP_REPORT_FEATURES = 0xA6,
  OP_REPORT_CURRENT_LATENCY = 0xA8,
  OP_ABORT = 0xFF,
};

enum AbortReason : uint8_t { ABORT_UNRECOGNIZED = 0, ABORT_REFUSED = 4 };

// ---- Zustand ----------------------------------------------------------------
static Preferences prefs;
static bool g_fs_ok = false;
static uint16_t g_pa = 0x1000;     // 1.0.0.0
static char g_osd[15] = "UxPlay";  // max. 14 Zeichen
static uint32_t g_vendor = 0x000000;
static bool g_active = false;      // wir sind Active Source
// Verhalten ohne AirPlay-Session (nicht Active Source), NVS "idle":
//  grab  = LA halten, Tasten annehmen (alt; Vestel leitet dann auch die Menü-Taste her)
//  abort = LA halten, Tasten mit Feature Abort zurückweisen (g_idle_reason)
//  hide  = LA freigeben, der TV sieht kein Gerät mehr und behält seine Tasten
//  bounce= LA halten, jede weitergeleitete Taste als 40:44:xx/40:45 an den TV zurück
enum IdleMode : uint8_t { IDLE_GRAB, IDLE_ABORT, IDLE_HIDE, IDLE_BOUNCE };
static uint8_t g_idle_mode = IDLE_HIDE;
static uint8_t g_idle_reason = 0;    // Feature-Abort-Grund (0 unrecognized, 4 refused)
static uint32_t g_la_used_at = 0;    // letzter Befehl, der die LA brauchte
// Keepalive gegen den Auto-Off des TV, nur solange wir Active Source sind
// (UxPlay-Hook: client -> on, disconnect -> inactive). NVS "kamin"/"kaframe".
// Frame im tx-Format; das Initiator-Nibble wird durch die eigene LA ersetzt.
static uint16_t g_ka_min = 20;
static String g_ka_frame = "4F:82:10:00";
static uint32_t g_ka_last = 0;
// Test-Schalter (nur RAM): feste LA mit eigener Geräterolle, keine Auto-Antworten
static bool g_la_forced = false;
static uint8_t g_devtype = 4;       // DEVTYPE_PLAYBACK
static bool g_quiet = false;
// Session gewünscht: gesetzt von on/as (Hook client/video-start), gelöscht von
// inactive/standby. Nur dann beantwortet die Bridge Set Stream Path (86) auf ihre
// PA mit Active Source. Der TV schickt nach 9D sofort wieder 0F:86 auf HDMI1;
// ohne diese Sperre wäre sie danach wieder aktiv und idle hide griffe nie.
static bool g_want_source = false;
// Standby absichern: Im Boot-Fenster des TV (~9..15 s nach dem Wecken) wird 40:36
// geACKt, aber ignoriert. Daher nach dem Senden alle 5 s per 8F prüfen und bis
// 45 s lang wiederholen, bis der TV Standby meldet.
static uint32_t g_sb_until = 0, g_sb_next = 0;
static int g_tv_power = -1;        // -1 unbekannt, sonst CEC-Power-Status
static bool g_show_echo = true;  // eigene Frames (tx, ggf. nack) ins Log
static bool g_line_low_reported = false;

static uint8_t la() { return cec::logical_address(); }

// ---- Ereignis-Ringpuffer ----------------------------------------------------
namespace {
constexpr int kLogN = 320;  // ~35 KB; /api/log liefert höchstens 128 Zeilen pro Abruf
struct LogLine {
  uint32_t seq;
  uint32_t ms;
  char text[100];
};
LogLine g_log[kLogN];
uint32_t g_log_seq = 0;  // Sequenznummer der nächsten Zeile
}  // namespace

void emit(const char *fmt, ...) {
  LogLine &l = g_log[g_log_seq % kLogN];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(l.text, sizeof(l.text), fmt, ap);
  va_end(ap);
  l.seq = g_log_seq++;
  l.ms = millis();
  Serial.println(l.text);
}

static void json_escape(String &out, const char *s) {
  for (; *s; ++s) {
    char c = *s;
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

void app_log_json(uint32_t since, String &out) {
  uint32_t first = g_log_seq > kLogN ? g_log_seq - kLogN : 0;
  if (since < first || since > g_log_seq) since = first;
  uint32_t end = g_log_seq - since > 128 ? since + 128 : g_log_seq;  // Rest per ?since=<next>
  out = "{\"next\":";
  out += end;
  out += ",\"lines\":[";
  for (uint32_t s = since; s < end; ++s) {
    const LogLine &l = g_log[s % kLogN];
    if (s != since) out += ',';
    out += "{\"seq\":";
    out += l.seq;
    out += ",\"ms\":";
    out += l.ms;
    out += ",\"text\":\"";
    json_escape(out, l.text);
    out += "\"}";
  }
  out += "]}";
}

// ---- Hilfsfunktionen --------------------------------------------------------
static void pa_str(uint16_t pa, char *out, size_t n) {
  snprintf(out, n, "%u.%u.%u.%u", (pa >> 12) & 0xF, (pa >> 8) & 0xF, (pa >> 4) & 0xF, pa & 0xF);
}

static bool parse_pa(const char *s, uint16_t &out) {
  unsigned a, b, c, d;
  if (sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return false;
  if (a > 15 || b > 15 || c > 15 || d > 15) return false;
  out = (a << 12) | (b << 8) | (c << 4) | d;
  return true;
}

static int hex_frame(char *out, size_t n, const uint8_t *d, size_t len) {
  int p = 0;
  out[0] = 0;
  for (size_t i = 0; i < len && p < (int)n - 3; ++i) p += snprintf(out + p, n - p, i ? ":%02X" : "%02X", d[i]);
  return p;
}

// Hexbytes, Trenner ':' ' ' ',' '-' erlaubt. Liefert Anzahl oder -1.
static int parse_hex_bytes(const char *s, uint8_t *out, size_t max) {
  size_t n = 0;
  while (*s) {
    while (*s == ':' || *s == ' ' || *s == ',' || *s == '-') ++s;
    if (!*s) break;
    if (!isxdigit((unsigned char)s[0]) || !isxdigit((unsigned char)s[1])) return -1;
    if (n >= max) return -1;
    char tmp[3] = {s[0], s[1], 0};
    out[n++] = (uint8_t)strtoul(tmp, nullptr, 16);
    s += 2;
  }
  return (int)n;
}

// Zerlegt `s` in Wörter (in place). Liefert Anzahl.
static int split(char *s, char **argv, int max) {
  int n = 0;
  while (*s && n < max) {
    while (*s == ' ' || *s == '\t') ++s;
    if (!*s) break;
    argv[n++] = s;
    while (*s && *s != ' ' && *s != '\t') ++s;
    if (*s) *s++ = 0;
  }
  return n;
}

// Logische Adresse: Dezimalzahl 0..15 oder Name (tv, audio, playback1, broadcast ...)
static int parse_la(const char *s) {
  if (isdigit((unsigned char)s[0])) {
    for (const char *p = s; *p; ++p)
      if (!isdigit((unsigned char)*p)) return -1;
    int v = atoi(s);
    return v >= 0 && v <= 15 ? v : -1;
  }
  for (int i = 0; i < 16; ++i)
    if (!strcasecmp(names::la_name(i), s)) return i;
  if (!strcasecmp(s, "all") || !strcasecmp(s, "bc")) return 15;
  return -1;
}

static int parse_opcode(const char *s) {
  const names::OpInfo *o = names::op_by_name(s);
  if (o) return o->code;
  uint8_t b;
  if (!strncasecmp(s, "0x", 2)) s += 2;
  if (strlen(s) == 2 && parse_hex_bytes(s, &b, 1) == 1) return b;
  return -1;
}

// Klartext-Auswertung eines Frames als "key=value ..." (für "# ..." Zeilen)
static void decode_frame(const uint8_t *d, size_t len, char *out, size_t n) {
  out[0] = 0;
  if (len < 2) {
    snprintf(out, n, "poll");
    return;
  }
  uint8_t op = d[1];
  const uint8_t *a = d + 2;
  size_t na = len - 2;
  char pa[16];
  switch (op) {
    case OP_REPORT_POWER_STATUS:
      if (na >= 1) snprintf(out, n, "power=%s", names::power_status(a[0]));
      return;
    case OP_CEC_VERSION:
      if (na >= 1) snprintf(out, n, "cec-version=%s", names::cec_version(a[0]));
      return;
    case OP_DEVICE_VENDOR_ID:
      if (na >= 3) {
        uint32_t v = (a[0] << 16) | (a[1] << 8) | a[2];
        const char *vn = names::vendor_name(v);
        snprintf(out, n, "vendor-id=%06X vendor=%s", (unsigned)v, vn ? vn : "unknown");
      }
      return;
    case OP_SET_OSD_NAME: {
      char s[16] = {0};
      memcpy(s, a, na < 15 ? na : 15);
      snprintf(out, n, "osd-name=\"%s\"", s);
      return;
    }
    case OP_SET_MENU_LANGUAGE:
      if (na >= 3) snprintf(out, n, "menu-language=%c%c%c", a[0], a[1], a[2]);
      return;
    case OP_REPORT_PHYSICAL_ADDRESS:
      if (na >= 3) {
        static const char *types[] = {"tv", "recorder", "reserved", "tuner", "playback", "audio", "switch", "processor"};
        pa_str((a[0] << 8) | a[1], pa, sizeof(pa));
        snprintf(out, n, "physical-address=%s device-type=%s", pa, a[2] < 8 ? types[a[2]] : "unknown");
      }
      return;
    case OP_ACTIVE_SOURCE:
    case OP_INACTIVE_SOURCE:
    case OP_SET_STREAM_PATH:
    case OP_ROUTING_INFORMATION:
      if (na >= 2) {
        pa_str((a[0] << 8) | a[1], pa, sizeof(pa));
        snprintf(out, n, "%s=%s", names::op_name(op), pa);
      }
      return;
    case OP_ROUTING_CHANGE:
      if (na >= 4) {
        char pb[16];
        pa_str((a[0] << 8) | a[1], pa, sizeof(pa));
        pa_str((a[2] << 8) | a[3], pb, sizeof(pb));
        snprintf(out, n, "routing-from=%s routing-to=%s", pa, pb);
      }
      return;
    case OP_REPORT_AUDIO_STATUS:
      if (na >= 1) snprintf(out, n, "volume=%u mute=%u", a[0] & 0x7F, a[0] >> 7);
      return;
    case OP_SYSTEM_AUDIO_MODE_STATUS:
      if (na >= 1) snprintf(out, n, "system-audio-mode=%s", a[0] ? "on" : "off");
      return;
    case OP_MENU_STATUS:
      if (na >= 1) snprintf(out, n, "menu=%s", a[0] ? "deactivated" : "activated");
      return;
    case OP_DECK_STATUS:
      if (na >= 1) snprintf(out, n, "deck-status=0x%02X", a[0]);
      return;
    case OP_FEATURE_ABORT:
      if (na >= 2) {
        const char *on = names::op_name(a[0]);
        snprintf(out, n, "feature-abort=%s reason=%s", on ? on : "?", names::abort_reason(a[1]));
      }
      return;
    case OP_REPORT_FEATURES:
      if (na >= 3) {
        int p = snprintf(out, n, "cec-version=%s device-types=0x%02X rc-profile=0x%02X", names::cec_version(a[0]), a[1], a[2]);
        if (na >= 4) snprintf(out + p, n - p, " device-features=0x%02X", a[3]);
      }
      return;
    case OP_REPORT_CURRENT_LATENCY:
      if (na >= 3) {
        pa_str((a[0] << 8) | a[1], pa, sizeof(pa));
        snprintf(out, n, "latency-pa=%s video-latency=%ums flags=0x%02X", pa, a[2] > 1 ? (a[2] - 1) * 2 : 0, na >= 4 ? a[3] : 0);
      }
      return;
    case OP_USER_CONTROL_PRESSED:
      if (na >= 1) {
        const char *k = names::ui_name(a[0]);
        if (k)
          snprintf(out, n, "key=%s", k);
        else
          snprintf(out, n, "key=0x%02X", a[0]);
      }
      return;
    case OP_VENDOR_COMMAND_WITH_ID:
      if (na >= 3) {
        uint32_t v = (a[0] << 16) | (a[1] << 8) | a[2];
        int p = snprintf(out, n, "vendor-id=%06X data=", (unsigned)v);
        hex_frame(out + p, n - p, a + 3, na - 3);
      }
      return;
    default:
      if (na) {
        int p = snprintf(out, n, "args=");
        hex_frame(out + p, n - p, a, na);
      }
      return;
  }
}

// ---- Senden -----------------------------------------------------------------
static cec::TxResult send(uint8_t dest, const uint8_t *payload, size_t n, uint8_t retries = 2) {
  uint8_t buf[cec::kMaxFrame];
  if (n + 1 > sizeof(buf)) return cec::TxResult::LineError;
  buf[0] = (la() << 4) | (dest & 0x0F);
  memcpy(buf + 1, payload, n);
  return cec::transmit(buf, n + 1, retries);
}

static cec::TxResult send_op(uint8_t dest, uint8_t op) { return send(dest, &op, 1); }

static cec::TxResult report_pa() {
  uint8_t p[] = {OP_REPORT_PHYSICAL_ADDRESS, (uint8_t)(g_pa >> 8), (uint8_t)g_pa, g_devtype};
  return send(LA_BROADCAST, p, sizeof(p));
}

static void set_active(bool a) {
  if (a != g_active) {
    g_active = a;
    g_ka_last = millis();
    if (a) g_sb_until = 0;  // neue Session bricht ausstehendes Standby ab
    emit("ev active-source %d", a);
  }
  g_la_used_at = millis();  // hide: LA erst nach kurzer Ruhe freigeben (Antworten abwarten)
}

static const char *idle_name(uint8_t m) {
  return m == IDLE_GRAB ? "grab" : m == IDLE_ABORT ? "abort" : m == IDLE_BOUNCE ? "bounce" : "hide";
}

static cec::TxResult send_active_source() {
  uint8_t p[] = {OP_ACTIVE_SOURCE, (uint8_t)(g_pa >> 8), (uint8_t)g_pa};
  cec::TxResult r = send(LA_BROADCAST, p, sizeof(p));
  if (r == cec::TxResult::Ok) set_active(true);
  return r;
}

static void feature_abort(uint8_t dest, uint8_t op, uint8_t reason) {
  uint8_t p[] = {OP_FEATURE_ABORT, op, reason};
  send(dest, p, sizeof(p), 1);
}

// Logische Adresse per Polling holen (Spec 10.2.1): Header-only-Frame an die
// Kandidatenadresse; NACK heißt frei.
static void allocate_la() {
  if (!cec::ready()) return;
  static const uint8_t candidates[] = {4, 8, 11};
  uint8_t got = cec::kUnregistered;
  cec::set_logical_address(cec::kUnregistered);
  for (uint8_t c : candidates) {
    uint8_t hdr = (c << 4) | c;
    cec::TxResult r = cec::transmit(&hdr, 1, 1);
    if (r == cec::TxResult::Nack) {
      got = c;
      break;
    }
    if (r != cec::TxResult::Ok) {
      emit("ev la-poll-failed %u %s", c, cec::tx_result_name(r));
      break;
    }
  }
  cec::set_logical_address(got);
  emit("ev la %u", got);
  if (got != cec::kUnregistered) report_pa();
}

static bool ensure_la() {
  g_la_used_at = millis();
  if (la() == cec::kUnregistered) allocate_la();
  return la() != cec::kUnregistered;
}

// ---- Lernmodus --------------------------------------------------------------
namespace {
constexpr int kLearnMax = 8;
struct Learn {
  bool active;
  int from;  // -1 = beliebiger Initiator
  int count;
  uint8_t frames[kLearnMax][cec::kMaxFrame];
  uint8_t lens[kLearnMax];
};
Learn g_learn;
}  // namespace

// ---- Empfang ----------------------------------------------------------------
static void log_frame(const cec::Frame &f) {
  char hex[64], dec[96], opbuf[8];
  hex_frame(hex, sizeof(hex), f.data, f.len);
  decode_frame(f.data, f.len, dec, sizeof(dec));
  uint8_t ini = f.data[0] >> 4, dst = f.data[0] & 0xF;
  const char *on = f.len >= 2 ? names::op_name(f.data[1]) : "poll";
  if (!on) {
    snprintf(opbuf, sizeof(opbuf), "op-%02X", f.data[1]);
    on = opbuf;
  }
  if (f.len < 2) dec[0] = 0;
  if (f.partial) dec[0] = 0;
  emit("%s %s %u>%u %s%s%s%s%s", f.echo ? "tx" : "rx", hex, ini, dst, on, f.nack ? " nack" : "", f.partial ? " partial" : "",
       dec[0] ? " " : "", dec);
}

static void handle_frame(const cec::Frame &f) {
  if (f.echo) {
    if (g_show_echo) log_frame(f);
    return;
  }
  // Fremde Polls (TV fragt ~alle paar Sekunden, ob LA 4 noch da ist) nicht ins
  // Log: Sie verdrängten im 128er-Ring alles andere, z. B. OTA-Fehler.
  if (f.len < 2 && !f.partial) return;
  log_frame(f);
  if (f.partial) return;  // abgebrochener fremder Frame: nur Monitor

  if (g_learn.active && g_learn.count < kLearnMax && (g_learn.from < 0 || (f.data[0] >> 4) == g_learn.from)) {
    memcpy(g_learn.frames[g_learn.count], f.data, f.len);
    g_learn.lens[g_learn.count] = f.len;
    g_learn.count++;
  }
  if (f.len < 2) return;  // Polling

  uint8_t ini = f.data[0] >> 4, dst = f.data[0] & 0xF, op = f.data[1];
  const uint8_t *arg = f.data + 2;
  size_t nargs = f.len - 2;
  bool bc = dst == LA_BROADCAST;
  bool to_us = !bc && dst == la() && la() != cec::kUnregistered;
  if (ini == LA_TV && op != OP_STANDBY && op != OP_REPORT_POWER_STATUS) g_tv_power = 0;  // TV spricht
  if (!bc && !to_us) return;  // fremder Directed-Frame, nur mitgeloggt
  if (g_quiet && to_us) return;  // quiet: nur ACK und Log, Antworten per tx von Hand

  switch (op) {
    case OP_GIVE_PHYSICAL_ADDRESS:
      if (to_us) report_pa();
      break;
    case OP_GIVE_OSD_NAME:
      if (to_us) {
        uint8_t p[1 + 14];
        size_t n = strlen(g_osd);
        p[0] = OP_SET_OSD_NAME;
        memcpy(p + 1, g_osd, n);
        send(ini, p, 1 + n);
      }
      break;
    case OP_GIVE_DEVICE_POWER_STATUS:
      if (to_us) {
        uint8_t p[] = {OP_REPORT_POWER_STATUS, 0x00};
        send(ini, p, sizeof(p));
      }
      break;
    case OP_GIVE_DEVICE_VENDOR_ID:
      if (to_us) {
        uint8_t p[] = {OP_DEVICE_VENDOR_ID, (uint8_t)(g_vendor >> 16), (uint8_t)(g_vendor >> 8), (uint8_t)g_vendor};
        send(LA_BROADCAST, p, sizeof(p));
      }
      break;
    case OP_GET_CEC_VERSION:
      if (to_us) {
        uint8_t p[] = {OP_CEC_VERSION, CEC_VERSION_1_4};
        send(ini, p, sizeof(p));
      }
      break;
    case OP_MENU_REQUEST:
      if (to_us) {
        uint8_t p[] = {OP_MENU_STATUS, 0x00};
        send(ini, p, sizeof(p));
      }
      break;
    case OP_GIVE_DECK_STATUS:
      if (to_us) {
        uint8_t p[] = {OP_DECK_STATUS, g_active ? (uint8_t)0x11 : (uint8_t)0x1A};  // play / stop
        send(ini, p, sizeof(p));
      }
      break;
    case OP_REQUEST_ACTIVE_SOURCE:
      if (g_active) send_active_source();
      break;
    case OP_SET_STREAM_PATH:
      if (nargs >= 2 && ((arg[0] << 8) | arg[1]) == g_pa) {
        if (g_want_source || g_idle_mode == IDLE_GRAB) {
          emit("ev stream-path");
          send_active_source();
        } else {
          emit("ev stream-path ignoriert (keine Session)");
        }
      }
      break;
    case OP_ROUTING_CHANGE:
      if (nargs >= 4 && ((arg[2] << 8) | arg[3]) != g_pa) set_active(false);
      break;
    case OP_ACTIVE_SOURCE:
      if (nargs >= 2 && ((arg[0] << 8) | arg[1]) != g_pa) set_active(false);
      break;
    case OP_STANDBY:
      set_active(false);
      if (ini == LA_TV) g_tv_power = 1;
      emit("ev standby from %u", ini);
      break;
    case OP_REPORT_POWER_STATUS:
      if (ini == LA_TV && nargs >= 1) {
        g_tv_power = arg[0];
        emit("ev tv-power %s", names::power_status(g_tv_power));
      }
      break;
    case OP_USER_CONTROL_PRESSED:
      if (to_us && !g_active && g_idle_mode == IDLE_BOUNCE && nargs >= 1) {
        uint8_t p[] = {OP_USER_CONTROL_PRESSED, arg[0]};
        cec::TxResult r = send(LA_TV, p, sizeof(p), 1);
        emit("ev key 0x%02X an TV zurück: %s", arg[0], cec::tx_result_name(r));
        break;
      }
      if (to_us && !g_active && g_idle_mode != IDLE_GRAB) {
        // Keine Session: Taste zurückweisen, damit der TV sie selbst verarbeitet
        feature_abort(ini, OP_USER_CONTROL_PRESSED, g_idle_reason);
        emit("ev key 0x%02X abgewiesen (idle %s)", nargs ? arg[0] : 0, idle_name(g_idle_mode));
        break;
      }
      if (to_us && nargs >= 1) {
        const char *k = names::ui_name(arg[0]);
        if (k)
          emit("ev key %s press", k);
        else
          emit("ev key 0x%02X press", arg[0]);
      }
      break;
    case OP_USER_CONTROL_RELEASED:
      if (to_us && !g_active && g_idle_mode == IDLE_BOUNCE) {
        send_op(LA_TV, OP_USER_CONTROL_RELEASED);
        break;
      }
      if (to_us && (g_active || g_idle_mode == IDLE_GRAB)) emit("ev key release");
      break;
    case OP_VENDOR_COMMAND:
    case OP_VENDOR_COMMAND_WITH_ID:
    case OP_VENDOR_REMOTE_DOWN:
    case OP_VENDOR_REMOTE_UP:
      // Herstellerspezifisch: nicht abweisen, nur mitschneiden (Log/Lernmodus)
      break;
    case OP_ABORT:
      if (to_us) feature_abort(ini, op, ABORT_REFUSED);
      break;
    default: {
      // Spec: unbekannte Directed-Opcodes mit Feature Abort beantworten, nie
      // Broadcasts und nie Antwort-/Statusnachrichten selbst
      const names::OpInfo *o = names::op_by_code(op);
      bool is_reply = op == OP_FEATURE_ABORT || (o && !(o->flags & (names::OPF_QUERY | names::OPF_UNSAFE)));
      if (to_us && !is_reply) feature_abort(ini, op, ABORT_UNRECOGNIZED);
      break;
    }
  }
}

void app_pump() {
  esp_task_wdt_reset();  // lange Befehle (probe, learn, Update) rufen app_pump laufend auf
  cec::Frame f;
  while (cec::receive(f)) handle_frame(f);
}

// Wartet auf einen Frame von `from` (15 = beliebig) mit Opcode `op` oder einen
// Feature Abort für `aborted_op`. Verarbeitet alles andere normal weiter.
// Rückgabe: 1 = Antwort, 2 = Feature Abort, 0 = Timeout.
static int wait_reply(uint8_t from, int op, int aborted_op, uint32_t timeout_ms, cec::Frame &out) {
  uint32_t t0 = millis();
  while (millis() - t0 < timeout_ms) {
    cec::Frame f;
    esp_task_wdt_reset();
    while (cec::receive(f)) {
      handle_frame(f);
      if (f.echo || f.len < 2) continue;
      uint8_t ini = f.data[0] >> 4;
      if (from != LA_BROADCAST && ini != from) continue;
      if (op >= 0 && f.data[1] == op) {
        out = f;
        return 1;
      }
      if (aborted_op >= 0 && f.data[1] == OP_FEATURE_ABORT && f.len >= 3 && f.data[2] == aborted_op) {
        out = f;
        return 2;
      }
    }
    delay(2);
  }
  return 0;
}

// ---- Befehle ----------------------------------------------------------------
static void reply_tx(Print &out, cec::TxResult r, const char *what) {
  if (r == cec::TxResult::Ok)
    out.printf("ok %s\n", what);
  else
    out.printf("err %s %s\n", what, cec::tx_result_name(r));
}

// Sendet Opcode + Operanden und wartet auf die passende Antwort bzw. einen
// Feature Abort. Rückgabe wie wait_reply, -1 = Sendefehler (z. B. NACK).
static int do_ask(Print &out, uint8_t dest, uint8_t op, const uint8_t *args, size_t nargs, uint32_t timeout_ms,
                  cec::Frame *reply_out = nullptr, bool verbose = true) {
  const names::OpInfo *o = names::op_by_code(op);
  uint8_t p[cec::kMaxFrame];
  p[0] = op;
  if (nargs) memcpy(p + 1, args, nargs);
  cec::TxResult r = send(dest, p, 1 + nargs, 1);
  if (r != cec::TxResult::Ok) {
    if (verbose) out.printf("# %s %s\n", o ? o->name : "op", cec::tx_result_name(r));
    return -1;
  }
  int reply_op = (o && (o->flags & names::OPF_QUERY)) ? o->reply : -1;
  cec::Frame f;
  int w = wait_reply(dest, reply_op, op, timeout_ms, f);
  if (w > 0) {
    if (verbose) {
      char hex[64], dec[100];
      hex_frame(hex, sizeof(hex), f.data, f.len);
      decode_frame(f.data, f.len, dec, sizeof(dec));
      out.printf("# reply %s %s\n", hex, dec);
    }
    if (reply_out) *reply_out = f;
  }
  return w;
}

static void cmd_help(Print &out) {
  out.print(
      "#  on | ivo | as | inactive    TV an+Quelle | nur Image View On | nur Active Source | Inactive Source\n"
      "#  la [<n> [devtype]|auto]     LA fest setzen (Test, nur RAM) | normal\n"
      "#  quiet 0|1                   1 = keine Auto-Antworten auf Directed-Frames (Test)\n"
      "#  keepalive off|<min> [frame]  Frame alle n min, solange Active Source (Std. 20 4F:82:10:00)\n"
      "#  idle grab|abort|hide|bounce [grund]  ohne Session: Tasten annehmen | abweisen |\n"
      "#                              LA freigeben (Standard) | an den TV zurueckgeben\n"
      "#  standby [all]               TV (bzw. alle Geraete) in Standby\n"
      "#  power                       TV-Power-Status abfragen\n"
      "#  tvinfo [la]                 TV (bzw. Geraet) komplett abfragen\n"
      "#  scan                        Geraete am Bus suchen (Polling 0..14) und abfragen\n"
      "#  probe [la] [all]            unterstuetzte Opcodes ermitteln (Standard: nur Abfragen)\n"
      "#  key <name|hex> [la]         Fernbedienungstaste senden (keys = Liste)\n"
      "#  send <opcode> [la [hex]]    beliebigen Opcode senden (Name oder Hex, ops = Liste)\n"
      "#  ask <opcode> [la [hex]]     senden und auf Antwort/Feature Abort warten\n"
      "#  tx <hex>                    Rohframe inkl. Header, z.B. tx 40:04\n"
      "#  learn <name> [sek] [la]     naechste Frames mitschneiden und als Makro speichern\n"
      "#  macro list | show <n> | del <n> | save <n> <frame>[,<frame>|,wait <ms>]...\n"
      "#  play <name> [as-me]         Makro abspielen (as-me: Initiator = eigene Adresse)\n"
      "#  ops | keys | log [n]        Opcodes / Tasten / letzte Meldungen\n"
      "#  pa [a.b.c.d] | name [text] | vendor [hex6] | poll | echo 0|1\n"
      "#  wifi [ssid <s>|psk <p>|on|off|reconnect] | hostname [h]\n"
      "#  ota [update [force]]         Firmware vom neuesten GitHub-Release\n"
      "#  pwrbtn [ms] | status | version | reboot\n");
  out.println("ok help");
}

static void cmd_status(Print &out) {
  char pa[16];
  pa_str(g_pa, pa, sizeof(pa));
  cec::Stats s = cec::stats();
  int ecode;
  const char *estep = cec::init_error(&ecode);
  out.printf("ok cec=%s", cec::ready() ? "ready" : estep);
  if (!cec::ready()) out.printf("/0x%x", ecode);
  out.printf(" fw=%s la=%u pa=%s active=%d tv=%s line=%s gpio=%d name=\"%s\" rx=%u rxerr=%u rxovf=%u tx=%u nack=%u arb=%u "
             "txerr=%u acks=%u heap=%u uptime=%lu",
             fw_version(), la(), pa, g_active, names::power_status(g_tv_power), cec::line_high() ? "high" : "low", CEC_GPIO, g_osd,
             s.rx_frames, s.rx_errors, s.rx_overflow, s.tx_frames, s.tx_nack, s.tx_arb_lost, s.tx_errors,
             s.acks_sent, (unsigned)ESP.getFreeHeap(), (unsigned long)(millis() / 1000));
  net_status(out);
  out.println();
}

static void cmd_tvinfo(Print &out, uint8_t dest) {
  if (!ensure_la()) return (void)out.println("err tvinfo no-logical-address");
  // Power, CEC-Version, Vendor, OSD-Name, Menüsprache, Physical Address, Features (2.0)
  static const uint8_t queries[] = {0x8F, 0x9F, 0x8C, 0x46, 0x91, 0x83, 0xA5};
  int answered = 0;
  for (uint8_t q : queries) {
    const names::OpInfo *o = names::op_by_code(q);
    if (do_ask(out, dest, q, o->args, o->nargs, 1000) > 0) answered++;
  }
  // Aktive Quelle: Broadcast, antworten wird das aktive Gerät
  if (do_ask(out, LA_BROADCAST, 0x85, nullptr, 0, 1000) <= 0) out.println("# active-source=none");
  // Audiosystem (AVR/Soundbar), falls vorhanden
  uint8_t hdr = (la() << 4) | LA_AUDIO;
  if (cec::transmit(&hdr, 1, 1) == cec::TxResult::Ok) {
    do_ask(out, LA_AUDIO, 0x71, nullptr, 0, 1000);
    do_ask(out, LA_AUDIO, 0x7D, nullptr, 0, 1000);
  } else {
    out.println("# audio-system=none");
  }
  if (answered)
    out.printf("ok tvinfo %u\n", dest);
  else
    out.println("err tvinfo no-reply");
}

static void cmd_scan(Print &out) {
  uint8_t me = la();
  int found = 0;
  for (uint8_t a = 0; a < 15; ++a) {
    if (a == me) continue;
    uint8_t hdr = (me << 4) | a;
    if (cec::transmit(&hdr, 1, 1) != cec::TxResult::Ok) continue;
    found++;
    char line[200];
    int p = snprintf(line, sizeof(line), "# la=%u role=%s", a, names::la_name(a));
    static const uint8_t qs[] = {0x83, 0x8C, 0x46, 0x9F, 0x8F};
    for (uint8_t q : qs) {
      cec::Frame f;
      if (do_ask(out, a, q, nullptr, 0, 800, &f, false) == 1) {
        char dec[96];
        decode_frame(f.data, f.len, dec, sizeof(dec));
        p += snprintf(line + p, sizeof(line) - p, " %s", dec);
        if (p >= (int)sizeof(line)) break;
      }
    }
    out.println(line);
  }
  out.printf("ok scan %d\n", found);
}

static void cmd_probe(Print &out, uint8_t dest, bool all) {
  if (!ensure_la()) return (void)out.println("err probe no-logical-address");
  File file;
  if (g_fs_ok) {
    char path[24];
    snprintf(path, sizeof(path), "/probe-%u.txt", dest);
    file = LittleFS.open(path, "w");
  }
  int supported = 0, unsupported = 0, unknown = 0;
  for (size_t i = 0; i < names::kNumOps; ++i) {
    const names::OpInfo &o = names::kOps[i];
    if (o.flags & names::OPF_UNSAFE) continue;
    if (!all && !(o.flags & names::OPF_QUERY)) continue;
    if ((o.flags & names::OPF_BROADCAST) && !(o.flags & names::OPF_QUERY)) continue;  // nur Broadcast
    if (o.code == OP_FEATURE_ABORT) continue;
    cec::Frame f;
    int w = do_ask(out, dest, o.code, o.args, o.nargs, 600, &f, false);
    char res[100];
    if (w == 1) {
      char dec[72];
      decode_frame(f.data, f.len, dec, sizeof(dec));
      snprintf(res, sizeof(res), "supported reply %s", dec);
      supported++;
    } else if (w == 2) {
      uint8_t reason = f.len >= 4 ? f.data[3] : 0xFF;
      bool unrec = reason == ABORT_UNRECOGNIZED;
      // Abort (0xFF) MUSS mit Feature Abort beantwortet werden: das ist Erfolg
      if (o.code == OP_ABORT) unrec = false;
      snprintf(res, sizeof(res), "%s feature-abort=%s", unrec ? "unsupported" : "recognized", names::abort_reason(reason));
      if (unrec)
        unsupported++;
      else
        supported++;
    } else if (w == 0) {
      snprintf(res, sizeof(res), "unknown acked-no-reply");
      unknown++;
    } else {
      snprintf(res, sizeof(res), "unknown nack");
      unknown++;
    }
    char line[160];
    snprintf(line, sizeof(line), "# op=%02X name=%s %s", o.code, o.name, res);
    out.println(line);
    if (file) file.println(line + 2);
  }
  if (file) file.close();
  out.printf("ok probe la=%u supported=%d unsupported=%d unknown=%d\n", dest, supported, unsupported, unknown);
}

// ---- Makros (LittleFS, /m/<name>; Zeilen: Hexframe oder "wait <ms>") ----------
static bool valid_name(const char *n) {
  size_t l = strlen(n);
  if (!l || l > 24) return false;
  for (const char *p = n; *p; ++p)
    if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_') return false;
  return true;
}

static String macro_path(const char *name) { return String("/m/") + name; }

static void cmd_macro_list(Print &out) {
  if (!g_fs_ok) return (void)out.println("err macro no-filesystem");
  File dir = LittleFS.open("/m");
  int n = 0;
  if (dir && dir.isDirectory()) {
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
      out.printf("# %s\n", f.name());
      n++;
    }
  }
  out.printf("ok macros %d\n", n);
}

static bool macro_save(const char *name, const char *spec, Print &out) {
  if (!g_fs_ok) return out.println("err macro no-filesystem"), false;
  if (!valid_name(name)) return out.println("err macro bad-name (a-z0-9_- max 24)"), false;
  String s(spec);
  s.replace(';', ',');
  String content;
  int start = 0;
  while (start <= (int)s.length()) {
    int comma = s.indexOf(',', start);
    if (comma < 0) comma = s.length();
    String item = s.substring(start, comma);
    item.trim();
    start = comma + 1;
    if (!item.length()) continue;
    if (item.startsWith("wait")) {
      int ms = item.substring(4).toInt();
      if (ms <= 0 || ms > 10000) return out.println("err macro bad-wait"), false;
      content += "wait " + String(ms) + "\n";
    } else {
      uint8_t b[cec::kMaxFrame];
      int n = parse_hex_bytes(item.c_str(), b, sizeof(b));
      if (n < 1) return out.printf("err macro bad-frame %s\n", item.c_str()), false;
      char hex[64];
      hex_frame(hex, sizeof(hex), b, n);
      content += hex;
      content += "\n";
    }
  }
  if (!content.length()) return out.println("err macro empty"), false;
  LittleFS.mkdir("/m");
  File f = LittleFS.open(macro_path(name), "w");
  if (!f) return out.println("err macro write-failed"), false;
  f.print(content);
  f.close();
  return true;
}

static void cmd_macro_show(Print &out, const char *name) {
  if (!g_fs_ok || !valid_name(name)) return (void)out.println("err macro bad-name");
  File f = LittleFS.open(macro_path(name), "r");
  if (!f) return (void)out.println("err macro not-found");
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.length()) out.printf("# %s\n", l.c_str());
  }
  out.printf("ok macro %s\n", name);
}

static void cmd_play(Print &out, const char *name, bool as_me) {
  if (!g_fs_ok || !valid_name(name)) return (void)out.println("err play bad-name");
  File f = LittleFS.open(macro_path(name), "r");
  if (!f) return (void)out.println("err play not-found");
  if (as_me && !ensure_la()) return (void)out.println("err play no-logical-address");
  int sent = 0;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (!l.length()) continue;
    if (l.startsWith("wait")) {
      uint32_t t0 = millis(), ms = l.substring(4).toInt();
      while (millis() - t0 < ms) {
        app_pump();
        delay(2);
      }
      continue;
    }
    uint8_t b[cec::kMaxFrame];
    int n = parse_hex_bytes(l.c_str(), b, sizeof(b));
    if (n < 1) continue;
    if (as_me) b[0] = (la() << 4) | (b[0] & 0x0F);
    cec::TxResult r = cec::transmit(b, n, 2);
    if (r != cec::TxResult::Ok) {
      f.close();
      return (void)out.printf("err play %s frame=%d %s\n", name, sent + 1, cec::tx_result_name(r));
    }
    sent++;
    app_pump();
  }
  f.close();
  out.printf("ok play %s %d\n", name, sent);
}

static void cmd_learn(Print &out, const char *name, int sec, int from) {
  if (!valid_name(name)) return (void)out.println("err learn bad-name");
  if (sec < 1 || sec > 60) sec = 10;
  memset(&g_learn, 0, sizeof(g_learn));
  g_learn.from = from;
  g_learn.active = true;
  emit("ev learn start %s %ds", name, sec);
  uint32_t t0 = millis(), last_ms = 0;
  int last_count = 0;
  // Bis zum Timeout; nach dem ersten Frame höchstens 1,5 s Ruhe abwarten
  while (millis() - t0 < (uint32_t)sec * 1000) {
    app_pump();
    if (g_learn.count != last_count) {
      last_count = g_learn.count;
      last_ms = millis();
    }
    if (last_count && millis() - last_ms > 1500) break;
    if (g_learn.count >= kLearnMax) break;
    delay(2);
  }
  g_learn.active = false;
  if (!g_learn.count) return (void)out.println("err learn nothing-received");
  String spec;
  for (int i = 0; i < g_learn.count; ++i) {
    char hex[64];
    hex_frame(hex, sizeof(hex), g_learn.frames[i], g_learn.lens[i]);
    out.printf("# %s\n", hex);
    if (i) spec += ",";
    spec += hex;
  }
  if (macro_save(name, spec.c_str(), out)) out.printf("ok learn %s %d\n", name, g_learn.count);
}

static void handle_command_impl(char *line, Print &out) {
  char *argv[24];
  int argc = split(line, argv, 24);
  if (!argc || argv[0][0] == '#') return;
  const char *cmd = argv[0];
  // Rest der Zeile ab Wort `from` (für Texte mit Leerzeichen)
  auto rest = [&](int from) -> String {
    String s;
    for (int i = from; i < argc; ++i) {
      if (i > from) s += ' ';
      s += argv[i];
    }
    return s;
  };

  if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
    cmd_help(out);
  } else if (!strcmp(cmd, "version")) {
    out.printf("ok %s %s\n", fw_version(), TVCEC_IMAGE_BRIDGE);
  } else if (!strcmp(cmd, "status")) {
    cmd_status(out);
  } else if (!strcmp(cmd, "on")) {
    g_want_source = true;
    if (!ensure_la()) return (void)out.println("err on no-logical-address");
    cec::TxResult r = send_op(LA_TV, OP_IMAGE_VIEW_ON);
    if (r != cec::TxResult::Ok) return reply_tx(out, r, "on");
    delay(50);
    reply_tx(out, send_active_source(), "on");
  } else if (!strcmp(cmd, "ivo")) {
    if (!ensure_la()) return (void)out.println("err ivo no-logical-address");
    reply_tx(out, send_op(LA_TV, OP_IMAGE_VIEW_ON), "ivo");
  } else if (!strcmp(cmd, "as")) {
    g_want_source = true;
    if (!ensure_la()) return (void)out.println("err as no-logical-address");
    reply_tx(out, send_active_source(), "as");
  } else if (!strcmp(cmd, "inactive")) {
    g_want_source = false;
    ensure_la();  // hide kann die LA schon freigegeben haben; nicht von 15 senden
    uint8_t p[] = {OP_INACTIVE_SOURCE, (uint8_t)(g_pa >> 8), (uint8_t)g_pa};
    cec::TxResult r = send(LA_TV, p, sizeof(p));
    set_active(false);  // auch wenn der TV nicht ACKt: lokal keine Quelle mehr
    reply_tx(out, r, "inactive");
  } else if (!strcmp(cmd, "standby") || !strcmp(cmd, "off")) {
    bool all = argc > 1 && !strcmp(argv[1], "all");
    g_want_source = false;
    ensure_la();
    cec::TxResult r = send_op(all ? LA_BROADCAST : LA_TV, OP_STANDBY);
    if (r == cec::TxResult::Ok) {
      set_active(false);
      g_tv_power = 1;
      if (!all) {
        g_sb_until = millis() + 45000;
        g_sb_next = millis() + 5000;
      }
    }
    reply_tx(out, r, "standby");
  } else if (!strcmp(cmd, "power")) {
    cec::Frame f;
    int w = do_ask(out, LA_TV, OP_GIVE_DEVICE_POWER_STATUS, nullptr, 0, 1000, &f, false);
    if (w == 1 && f.len >= 3) {
      g_tv_power = f.data[2];
      out.printf("ok power %s\n", names::power_status(f.data[2]));
    } else {
      out.println(w < 0 ? "err power nack" : "err power no-reply");
    }
  } else if (!strcmp(cmd, "tvinfo")) {
    int d = argc > 1 ? parse_la(argv[1]) : 0;
    if (d < 0 || d == 15) return (void)out.println("err tvinfo bad-address");
    cmd_tvinfo(out, d);
  } else if (!strcmp(cmd, "scan")) {
    cmd_scan(out);
  } else if (!strcmp(cmd, "probe")) {
    int d = 0;
    bool all = false;
    for (int i = 1; i < argc; ++i) {
      if (!strcmp(argv[i], "all"))
        all = true;
      else
        d = parse_la(argv[i]);
    }
    if (d < 0 || d == 15) return (void)out.println("err probe bad-address");
    cmd_probe(out, d, all);
  } else if (!strcmp(cmd, "key")) {
    if (argc < 2) return (void)out.println("err key <name|hex> [la]");
    int code = names::ui_by_name(argv[1]);
    if (code < 0) code = parse_opcode(argv[1]);  // Hexbyte
    if (code < 0) return (void)out.println("err key unknown");
    int d = argc > 2 ? parse_la(argv[2]) : LA_TV;
    if (d < 0) return (void)out.println("err key bad-address");
    if (!ensure_la()) return (void)out.println("err key no-logical-address");
    uint8_t p[] = {OP_USER_CONTROL_PRESSED, (uint8_t)code};
    cec::TxResult r = send(d, p, sizeof(p));
    delay(80);
    if (r == cec::TxResult::Ok) r = send_op(d, OP_USER_CONTROL_RELEASED);
    reply_tx(out, r, "key");
  } else if (!strcmp(cmd, "send") || !strcmp(cmd, "ask")) {
    bool ask = cmd[0] == 'a';
    if (argc < 2) return (void)out.printf("err %s <opcode> [la] [hex]\n", cmd);
    int op = parse_opcode(argv[1]);
    if (op < 0) return (void)out.printf("err %s unknown-opcode\n", cmd);
    const names::OpInfo *o = names::op_by_code(op);
    int d = (o && (o->flags & names::OPF_BROADCAST) && !(o->flags & names::OPF_QUERY)) ? 15 : 0;
    int argi = 2;
    // Ziel ist immer das zweite Wort (Zahl 0..15 oder Name), danach Hexoperanden
    if (argc > 2) {
      d = parse_la(argv[2]);
      if (d < 0) return (void)out.printf("err %s bad-address (send <opcode> <la> [hex])\n", cmd);
      argi = 3;
    }
    uint8_t args[cec::kMaxFrame - 2];
    int nargs = 0;
    if (argc > argi) {
      nargs = parse_hex_bytes(rest(argi).c_str(), args, sizeof(args));
      if (nargs < 0) return (void)out.printf("err %s bad-hex\n", cmd);
    } else if (ask && o && o->nargs) {
      memcpy(args, o->args, o->nargs);
      nargs = o->nargs;
    }
    if (!ensure_la()) return (void)out.printf("err %s no-logical-address\n", cmd);
    if (!ask) {
      uint8_t p[cec::kMaxFrame];
      p[0] = op;
      memcpy(p + 1, args, nargs);
      return reply_tx(out, send(d, p, 1 + nargs), "send");
    }
    cec::Frame f;
    int w = do_ask(out, d, op, args, nargs, 1500, &f);
    if (w == 1) {
      const char *rn = names::op_name(f.data[1]);
      out.printf("ok ask reply %s\n", rn ? rn : "?");
    } else if (w == 2) {
      out.printf("ok ask feature-abort %s\n", names::abort_reason(f.len >= 4 ? f.data[3] : 0xFF));
    } else if (w == 0) {
      out.println("ok ask acked-no-reply");
    } else {
      out.println("err ask nack");
    }
  } else if (!strcmp(cmd, "tx")) {
    uint8_t buf[cec::kMaxFrame];
    int n = parse_hex_bytes(rest(1).c_str(), buf, sizeof(buf));
    if (n < 1) return (void)out.println("err tx bad-hex");
    reply_tx(out, cec::transmit(buf, n, 2), "tx");
  } else if (!strcmp(cmd, "learn")) {
    if (argc < 2) return (void)out.println("err learn <name> [sek] [la]");
    int sec = argc > 2 ? atoi(argv[2]) : 10;
    int from = argc > 3 ? parse_la(argv[3]) : -1;
    cmd_learn(out, argv[1], sec, from);
  } else if (!strcmp(cmd, "macro") || !strcmp(cmd, "macros")) {
    const char *sub = argc > 1 ? argv[1] : "list";
    if (!strcmp(sub, "list")) {
      cmd_macro_list(out);
    } else if (!strcmp(sub, "show") && argc > 2) {
      cmd_macro_show(out, argv[2]);
    } else if (!strcmp(sub, "del") && argc > 2) {
      if (g_fs_ok && valid_name(argv[2]) && LittleFS.remove(macro_path(argv[2])))
        out.printf("ok macro del %s\n", argv[2]);
      else
        out.println("err macro not-found");
    } else if (!strcmp(sub, "save") && argc > 3) {
      if (macro_save(argv[2], rest(3).c_str(), out)) out.printf("ok macro save %s\n", argv[2]);
    } else {
      out.println("err macro list|show <n>|del <n>|save <n> <frames>");
    }
  } else if (!strcmp(cmd, "play")) {
    if (argc < 2) return (void)out.println("err play <name> [as-me]");
    cmd_play(out, argv[1], argc > 2 && !strcmp(argv[2], "as-me"));
  } else if (!strcmp(cmd, "ops")) {
    for (size_t i = 0; i < names::kNumOps; ++i) {
      const names::OpInfo &o = names::kOps[i];
      out.printf("# %02X %s%s%s%s\n", o.code, o.name, (o.flags & names::OPF_QUERY) ? " query" : "",
                 (o.flags & names::OPF_BROADCAST) ? " broadcast" : "", (o.flags & names::OPF_UNSAFE) ? " unsafe" : "");
    }
    out.printf("ok ops %u\n", (unsigned)names::kNumOps);
  } else if (!strcmp(cmd, "keys")) {
    for (size_t i = 0; i < names::kNumUiCodes; ++i) out.printf("# %02X %s\n", names::kUiCodes[i].code, names::kUiCodes[i].name);
    out.printf("ok keys %u\n", (unsigned)names::kNumUiCodes);
  } else if (!strcmp(cmd, "log")) {
    uint32_t n = argc > 1 ? atoi(argv[1]) : 20;
    if (n < 1 || n > (uint32_t)kLogN) n = 20;
    uint32_t first = g_log_seq > n ? g_log_seq - n : 0;
    for (uint32_t s = first; s < g_log_seq; ++s)
      out.printf("# %lu %s\n", (unsigned long)g_log[s % kLogN].ms, g_log[s % kLogN].text);
    out.println("ok log");
  } else if (!strcmp(cmd, "pa")) {
    if (argc > 1) {
      uint16_t pa;
      if (!parse_pa(argv[1], pa)) return (void)out.println("err pa bad-format");
      bool changed = pa != g_pa;
      g_pa = pa;
      prefs.putUShort("pa", g_pa);
      if (changed && la() != cec::kUnregistered) {
        report_pa();
        if (g_active) send_active_source();
      }
    }
    char s[16];
    pa_str(g_pa, s, sizeof(s));
    out.printf("ok pa %s\n", s);
  } else if (!strcmp(cmd, "name")) {
    if (argc > 1) {
      String n = rest(1);
      if (n.length() > 14) return (void)out.println("err name too-long");
      strncpy(g_osd, n.c_str(), sizeof(g_osd) - 1);
      g_osd[sizeof(g_osd) - 1] = 0;
      prefs.putString("name", g_osd);
    }
    out.printf("ok name %s\n", g_osd);
  } else if (!strcmp(cmd, "keepalive")) {
    if (argc > 1) {
      if (!strcmp(argv[1], "off")) {
        g_ka_min = 0;
      } else {
        int m = atoi(argv[1]);
        if (m < 1 || m > 600) return (void)out.println("err keepalive off|<min 1..600> [frame]");
        g_ka_min = m;
      }
      if (argc > 2) {
        uint8_t b[cec::kMaxFrame];
        if (parse_hex_bytes(rest(2).c_str(), b, sizeof(b)) < 1) return (void)out.println("err keepalive bad-hex");
        g_ka_frame = rest(2);
        g_ka_frame.trim();
        prefs.putString("kaframe", g_ka_frame);
      }
      prefs.putUShort("kamin", g_ka_min);
      g_ka_last = millis();
    }
    out.printf("ok keepalive every=%umin frame=%s active=%d\n", g_ka_min, g_ka_frame.c_str(), g_active);
  } else if (!strcmp(cmd, "idle")) {
    if (argc > 1) {
      if (!strcmp(argv[1], "grab")) g_idle_mode = IDLE_GRAB;
      else if (!strcmp(argv[1], "abort")) g_idle_mode = IDLE_ABORT;
      else if (!strcmp(argv[1], "hide")) g_idle_mode = IDLE_HIDE;
      else if (!strcmp(argv[1], "bounce")) g_idle_mode = IDLE_BOUNCE;
      else return (void)out.println("err idle grab|abort|hide|bounce [grund 0..4]");
      if (argc > 2) g_idle_reason = atoi(argv[2]) & 0x07;
      prefs.putUChar("idle", g_idle_mode);
      prefs.putUChar("idlerc", g_idle_reason);
      g_la_used_at = millis();
      if (g_idle_mode != IDLE_HIDE && la() == cec::kUnregistered) allocate_la();
    }
    out.printf("ok idle %s reason=%u active=%d la=%u\n", idle_name(g_idle_mode), g_idle_reason, g_active, la());
  } else if (!strcmp(cmd, "vendor")) {
    if (argc > 1) {
      uint8_t b[3];
      if (parse_hex_bytes(argv[1], b, 3) != 3) return (void)out.println("err vendor bad-hex");
      g_vendor = (b[0] << 16) | (b[1] << 8) | b[2];
      prefs.putUInt("vendor", g_vendor);
    }
    out.printf("ok vendor %06X\n", (unsigned)g_vendor);
  } else if (!strcmp(cmd, "poll")) {
    allocate_la();
    out.printf("ok la %u\n", la());
  } else if (!strcmp(cmd, "la")) {
    // la <n> [devtype]: feste LA (sofort ACK) + Report Physical Address; la auto: normal
    if (argc > 1 && !strcmp(argv[1], "auto")) {
      g_la_forced = false;
      g_devtype = DEVTYPE_PLAYBACK;
      allocate_la();
    } else if (argc > 1) {
      int n = parse_la(argv[1]);
      if (n < 0 || n > 14) return (void)out.println("err la <0..14> [devtype] | auto");
      static const uint8_t kType[15] = {0, 1, 1, 3, 4, 5, 3, 3, 4, 1, 3, 4, 4, 4, 4};
      g_devtype = argc > 2 ? (uint8_t)strtoul(argv[2], nullptr, 16) : kType[n];
      g_la_forced = true;
      cec::set_logical_address(n);
      reply_tx(out, report_pa(), "la-report");
    }
    out.printf("ok la %u devtype=%u forced=%d quiet=%d\n", la(), g_devtype, g_la_forced, g_quiet);
  } else if (!strcmp(cmd, "quiet")) {
    if (argc > 1) g_quiet = atoi(argv[1]) != 0;
    out.printf("ok quiet %d\n", g_quiet);
  } else if (!strcmp(cmd, "echo")) {
    g_show_echo = argc > 1 && atoi(argv[1]) != 0;
    out.printf("ok echo %d\n", g_show_echo);
  } else if (!strcmp(cmd, "pwrbtn")) {
#if PWRBTN_GPIO >= 0
    int ms = argc > 1 ? atoi(argv[1]) : 200;
    if (ms < 50 || ms > 10000) return (void)out.println("err pwrbtn 50..10000ms");
    digitalWrite(PWRBTN_GPIO, HIGH);
    uint32_t t0 = millis();
    while (millis() - t0 < (uint32_t)ms) {
      app_pump();
      delay(2);
    }
    digitalWrite(PWRBTN_GPIO, LOW);
    out.printf("ok pwrbtn %d\n", ms);
#else
    out.println("err pwrbtn disabled");
#endif
  } else if (!strcmp(cmd, "reboot")) {
    out.println("ok reboot");
    Serial.flush();
    delay(300);
    ESP.restart();
  } else if (net_command(cmd, argc > 1 ? rest(1).c_str() : "", out)) {
    // vom Netzwerkteil erledigt
  } else {
    out.printf("err unknown-command %s\n", cmd);
  }
}

void app_command(const char *line, Print &out) {
  char buf[256];
  strncpy(buf, line, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = 0;
  for (char *p = buf; *p; ++p)
    if (*p == '\r' || *p == '\n') *p = ' ';
  handle_command_impl(buf, out);
}

// ---- Arduino ----------------------------------------------------------------
static char g_line[256];
static size_t g_line_len = 0;

static void pump_serial() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c < 0) break;
    if (c == '\r' || c == '\n') {
      if (g_line_len) {
        g_line[g_line_len] = 0;
        g_line_len = 0;
        app_command(g_line, Serial);
      }
    } else if (g_line_len < sizeof(g_line) - 1) {
      g_line[g_line_len++] = (char)c;
    }
  }
}

// CEC-Treiber starten; schlägt das fehl, laufen USB, WLAN und OTA trotzdem
// weiter und loop() versucht es alle 10 s erneut.
static bool try_cec_init() {
  static bool reported = false;
  if (cec::ready()) return true;
  if (!cec::begin(CEC_GPIO, CEC_INTERNAL_PULLUP)) {
    int code;
    const char *step = cec::init_error(&code);
    if (!reported) emit("ev cec-init-failed step=%s err=0x%x (%s)", step, code, esp_err_to_name(code));
    reported = true;
    return false;
  }
  emit("ev cec-ready gpio=%d", CEC_GPIO);
  delay(50);
  if (g_idle_mode != IDLE_HIDE) allocate_la();  // hide: LA erst, wenn ein Befehl sie braucht
  return true;
}

void setup() {
  Serial.begin(115200);  // USB-CDC: Baudrate egal

#if PWRBTN_GPIO >= 0
  digitalWrite(PWRBTN_GPIO, LOW);
  pinMode(PWRBTN_GPIO, OUTPUT);
#endif

  prefs.begin("cecbridge", false);
  g_pa = prefs.getUShort("pa", 0x1000);
  g_vendor = prefs.getUInt("vendor", 0x000000);
  g_idle_mode = prefs.getUChar("idle", IDLE_HIDE);
  if (g_idle_mode > IDLE_BOUNCE) g_idle_mode = IDLE_HIDE;
  g_idle_reason = prefs.getUChar("idlerc", 0);
  g_ka_min = prefs.getUShort("kamin", 20);
  g_ka_frame = prefs.getString("kaframe", "4F:82:10:00");
  String n = prefs.getString("name", "UxPlay");
  strncpy(g_osd, n.c_str(), sizeof(g_osd) - 1);

  g_fs_ok = LittleFS.begin(true);  // formatiert beim ersten Start

  // Recovery ohne USB: 3x Strom aus/an, jeweils innerhalb von 10 s nach dem Start
  // -> Setup-AP erzwingen (z. B. für neues WLAN). Der Zähler wird nach 10 s Laufzeit gelöscht.
  // Gezählt werden nur echte Einschaltvorgänge: Brownouts beim Hochfahren des NUC
  // (5Vsby bricht kurz ein), Watchdog- oder Panic-Neustarts lösen keinen AP aus.
  esp_reset_reason_t rr = esp_reset_reason();
  uint8_t boots = rr == ESP_RST_POWERON ? prefs.getUChar("bootcnt", 0) + 1 : 0;
  prefs.putUChar("bootcnt", boots >= 3 ? 0 : boots);
  bool recovery = boots >= 3;
  pinMode(0, INPUT_PULLUP);  // GPIO0 = BOOT-Taster: 3 s halten -> Setup-AP

  emit("ev boot %s %s gpio=%d fs=%d reset=%d bootcnt=%u", fw_version(), TVCEC_IMAGE_BRIDGE, CEC_GPIO, g_fs_ok, (int)rr,
       boots);
  net_begin();  // WLAN/OTA/Web zuerst: bleiben auch ohne funktionierendes CEC erreichbar
  if (recovery) net_force_ap(600000);
  try_cec_init();

  // Task-Watchdog auch für die Arduino-Loop (erst nach dem Setup, LittleFS-Format
  // beim ersten Start dauert): hängt sie 30 s, startet der ESP neu. Gefüttert wird
  // in loop(), app_pump() und wait_reply().
  esp_task_wdt_init(30, true);
  esp_task_wdt_add(nullptr);
}

void loop() {
  esp_task_wdt_reset();
  static bool bootcnt_cleared = false;
  if (!bootcnt_cleared && millis() > 10000) {
    bootcnt_cleared = true;
    if (prefs.getUChar("bootcnt", 0)) prefs.putUChar("bootcnt", 0);
  }
  static uint32_t boot_btn_since = 0;
  if (digitalRead(0) == LOW) {
    if (!boot_btn_since) boot_btn_since = millis() | 1;
    if (millis() - boot_btn_since > 3000) {
      boot_btn_since = 0xFFFFFFFF;  // nur einmal pro Druck
      net_force_ap(600000);
    }
  } else {
    boot_btn_since = 0;
  }
  static uint32_t last_init_try = 0;
  if (!cec::ready() && millis() - last_init_try > 10000) {
    last_init_try = millis();
    try_cec_init();
  }
  cec::service();
  app_pump();
  pump_serial();
  net_loop();

  // Leitung dauerhaft low: TV stromlos (ohne Pull-up) oder Verdrahtungsfehler
  uint32_t low = cec::line_low_for_us();
  if (low > 100000 && !g_line_low_reported) {
    g_line_low_reported = true;
    emit("ev line-stuck-low");
  } else if (low == 0 && g_line_low_reported) {
    g_line_low_reported = false;
    emit("ev line-ok");
  }

  // Ohne logische Adresse (z. B. TV beim Booten stromlos) alle 30 s neu versuchen
  static uint32_t last_try = 0;
  if (g_idle_mode != IDLE_HIDE && cec::ready() && la() == cec::kUnregistered && cec::line_high() && millis() - last_try > 30000) {
    last_try = millis();
    allocate_la();
  }
  if (g_sb_until && (int32_t)(millis() - g_sb_next) >= 0) {
    struct : Print {
      size_t write(uint8_t) override { return 1; }
    } sink;
    cec::Frame f;
    int w = do_ask(sink, LA_TV, OP_GIVE_DEVICE_POWER_STATUS, nullptr, 0, 1000, &f, false);
    int pw = (w == 1 && f.len >= 3) ? f.data[2] : -1;
    if (pw == 1 || pw == 3) {  // standby bzw. auf dem Weg dorthin
      emit("ev standby bestätigt (%s)", names::power_status(pw));
      g_sb_until = 0;
    } else if ((int32_t)(millis() - g_sb_until) >= 0) {
      emit("ev standby nicht bestätigt (power=%d), aufgegeben", pw);
      g_sb_until = 0;
    } else {
      emit("ev standby wiederholt (power=%d)", pw);
      send_op(LA_TV, OP_STANDBY);
      g_sb_next = millis() + 5000;
    }
  }
  if (g_ka_min && g_active && cec::ready() && millis() - g_ka_last > (uint32_t)g_ka_min * 60000UL) {
    g_ka_last = millis();
    uint8_t b[cec::kMaxFrame];
    int n = parse_hex_bytes(g_ka_frame.c_str(), b, sizeof(b));
    if (n > 0 && ensure_la()) {
      b[0] = (uint8_t)((la() << 4) | (b[0] & 0x0F));
      emit("ev keepalive %s", cec::tx_result_name(cec::transmit(b, n, 2)));
    }
  }
  // hide: ohne Session LA nach 10 s Ruhe freigeben. Der TV bekommt auf seine
  // Polls kein ACK mehr, sieht kein Gerät an HDMI1 und behält seine Tasten.
  if (g_idle_mode == IDLE_HIDE && !g_la_forced && !g_sb_until && !g_active && la() != cec::kUnregistered && millis() - g_la_used_at > 10000) {
    cec::set_logical_address(cec::kUnregistered);
    emit("ev la frei (idle hide)");
  }
  delay(1);
}
