#include "cec_names.h"

#include <string.h>
#include <strings.h>

namespace names {

#define B OPF_BROADCAST
#define Q OPF_QUERY
#define U OPF_UNSAFE

// clang-format off
const OpInfo kOps[] = {
  {0x00, "feature-abort",               0, 0, 0, {}},
  {0x04, "image-view-on",               U, 0, 0, {}},
  {0x05, "tuner-step-increment",        U, 0, 0, {}},
  {0x06, "tuner-step-decrement",        U, 0, 0, {}},
  {0x07, "tuner-device-status",         0, 0, 0, {}},
  {0x08, "give-tuner-device-status",    Q, 0x07, 1, {0x01}},   // 0x01 = einmal
  {0x09, "record-on",                   U, 0, 0, {}},
  {0x0A, "record-status",               0, 0, 0, {}},
  {0x0B, "record-off",                  U, 0, 0, {}},
  {0x0D, "text-view-on",                U, 0, 0, {}},
  {0x0F, "record-tv-screen",            U, 0, 0, {}},
  {0x1A, "give-deck-status",            Q, 0x1B, 1, {0x01}},
  {0x1B, "deck-status",                 0, 0, 0, {}},
  {0x32, "set-menu-language",           B, 0, 0, {}},
  {0x33, "clear-analogue-timer",        U, 0, 0, {}},
  {0x34, "set-analogue-timer",          U, 0, 0, {}},
  {0x35, "timer-status",                0, 0, 0, {}},
  {0x36, "standby",                     U, 0, 0, {}},
  {0x41, "play",                        U, 0, 0, {}},
  {0x42, "deck-control",                U, 0, 0, {}},
  {0x43, "timer-cleared-status",        0, 0, 0, {}},
  {0x44, "user-control-pressed",        U, 0, 0, {}},
  {0x45, "user-control-released",       0, 0, 0, {}},
  {0x46, "give-osd-name",               Q, 0x47, 0, {}},
  {0x47, "set-osd-name",                0, 0, 0, {}},
  {0x64, "set-osd-string",              U, 0, 0, {}},
  {0x67, "set-timer-program-title",     U, 0, 0, {}},
  {0x70, "system-audio-mode-request",   U, 0, 0, {}},
  {0x71, "give-audio-status",           Q, 0x7A, 0, {}},
  {0x72, "set-system-audio-mode",       U|B, 0, 0, {}},
  {0x7A, "report-audio-status",         0, 0, 0, {}},
  {0x7D, "give-system-audio-mode-status", Q, 0x7E, 0, {}},
  {0x7E, "system-audio-mode-status",    0, 0, 0, {}},
  {0x80, "routing-change",              U|B, 0, 0, {}},
  {0x81, "routing-information",         U|B, 0, 0, {}},
  {0x82, "active-source",               U|B, 0, 0, {}},
  {0x83, "give-physical-address",       Q, 0x84, 0, {}},
  {0x84, "report-physical-address",     B, 0, 0, {}},
  {0x85, "request-active-source",       Q|B, 0x82, 0, {}},
  {0x86, "set-stream-path",             U|B, 0, 0, {}},
  {0x87, "device-vendor-id",            B, 0, 0, {}},
  {0x89, "vendor-command",              U, 0, 0, {}},
  {0x8A, "vendor-remote-button-down",   U|B, 0, 0, {}},
  {0x8B, "vendor-remote-button-up",     B, 0, 0, {}},
  {0x8C, "give-device-vendor-id",       Q, 0x87, 0, {}},
  {0x8D, "menu-request",                Q, 0x8E, 1, {0x02}},   // 0x02 = Abfrage
  {0x8E, "menu-status",                 0, 0, 0, {}},
  {0x8F, "give-device-power-status",    Q, 0x90, 0, {}},
  {0x90, "report-power-status",         0, 0, 0, {}},
  {0x91, "get-menu-language",           Q, 0x32, 0, {}},
  {0x92, "select-analogue-service",     U, 0, 0, {}},
  {0x93, "select-digital-service",      U, 0, 0, {}},
  {0x97, "set-digital-timer",           U, 0, 0, {}},
  {0x99, "clear-digital-timer",         U, 0, 0, {}},
  {0x9A, "set-audio-rate",              U, 0, 0, {}},
  {0x9D, "inactive-source",             U, 0, 0, {}},
  {0x9E, "cec-version",                 0, 0, 0, {}},
  {0x9F, "get-cec-version",             Q, 0x9E, 0, {}},
  {0xA0, "vendor-command-with-id",      U|B, 0, 0, {}},
  {0xA1, "clear-external-timer",        U, 0, 0, {}},
  {0xA2, "set-external-timer",          U, 0, 0, {}},
  {0xA3, "report-short-audio-descriptor", 0, 0, 0, {}},
  {0xA4, "request-short-audio-descriptor", Q, 0xA3, 1, {0x02}}, // 0x02 = AC-3
  {0xA5, "give-features",               Q, 0xA6, 0, {}},        // CEC 2.0
  {0xA6, "report-features",             B, 0, 0, {}},           // CEC 2.0
  {0xA7, "request-current-latency",     B, 0, 0, {}},           // CEC 2.0
  {0xA8, "report-current-latency",      B, 0, 0, {}},           // CEC 2.0
  {0xC0, "initiate-arc",                U, 0, 0, {}},
  {0xC1, "report-arc-initiated",        0, 0, 0, {}},
  {0xC2, "report-arc-terminated",       0, 0, 0, {}},
  {0xC3, "request-arc-initiation",      U, 0, 0, {}},
  {0xC4, "request-arc-termination",     U, 0, 0, {}},
  {0xC5, "terminate-arc",               U, 0, 0, {}},
  {0xF8, "cdc-message",                 U|B, 0, 0, {}},
  {0xFF, "abort",                       Q, 0x00, 0, {}},        // Pflichtantwort: Feature Abort
};
const size_t kNumOps = sizeof(kOps) / sizeof(kOps[0]);

// User Control Codes (CEC 1.4b Tabelle 30 + CEC 2.0)
const CodeName kUiCodes[] = {
  {0x00, "select"}, {0x01, "up"}, {0x02, "down"}, {0x03, "left"}, {0x04, "right"},
  {0x05, "right-up"}, {0x06, "right-down"}, {0x07, "left-up"}, {0x08, "left-down"},
  {0x09, "root-menu"}, {0x0A, "setup-menu"}, {0x0B, "contents-menu"}, {0x0C, "favorite-menu"},
  {0x0D, "back"}, {0x0E, "media-top-menu"}, {0x0F, "media-context-menu"},
  {0x1D, "number-entry-mode"}, {0x1E, "11"}, {0x1F, "12"},
  {0x20, "0"}, {0x21, "1"}, {0x22, "2"}, {0x23, "3"}, {0x24, "4"},
  {0x25, "5"}, {0x26, "6"}, {0x27, "7"}, {0x28, "8"}, {0x29, "9"},
  {0x2A, "dot"}, {0x2B, "enter"}, {0x2C, "clear"}, {0x2F, "next-favorite"},
  {0x30, "ch-up"}, {0x31, "ch-down"}, {0x32, "previous-channel"}, {0x33, "sound-select"},
  {0x34, "input-select"}, {0x35, "info"}, {0x36, "help"}, {0x37, "page-up"}, {0x38, "page-down"},
  {0x40, "power"}, {0x41, "vol-up"}, {0x42, "vol-down"}, {0x43, "mute"},
  {0x44, "play"}, {0x45, "stop"}, {0x46, "pause"}, {0x47, "record"}, {0x48, "rewind"},
  {0x49, "fast-forward"}, {0x4A, "eject"}, {0x4B, "forward"}, {0x4C, "backward"},
  {0x4D, "stop-record"}, {0x4E, "pause-record"},
  {0x50, "angle"}, {0x51, "sub-picture"}, {0x52, "video-on-demand"}, {0x53, "epg"},
  {0x54, "timer-programming"}, {0x55, "initial-configuration"}, {0x56, "select-broadcast-type"},
  {0x57, "select-sound-presentation"}, {0x58, "audio-description"}, {0x59, "internet"},
  {0x5A, "3d-mode"},
  {0x60, "play-function"}, {0x61, "pause-play-function"}, {0x62, "record-function"},
  {0x63, "pause-record-function"}, {0x64, "stop-function"}, {0x65, "mute-function"},
  {0x66, "restore-volume-function"}, {0x67, "tune-function"}, {0x68, "select-media-function"},
  {0x69, "select-av-input-function"}, {0x6A, "select-audio-input-function"},
  {0x6B, "power-toggle"}, {0x6C, "power-off"}, {0x6D, "power-on"},
  {0x71, "blue"}, {0x72, "red"}, {0x73, "green"}, {0x74, "yellow"}, {0x75, "f5"}, {0x76, "data"},
};
const size_t kNumUiCodes = sizeof(kUiCodes) / sizeof(kUiCodes[0]);
// clang-format on

const OpInfo *op_by_code(uint8_t code) {
  for (size_t i = 0; i < kNumOps; ++i)
    if (kOps[i].code == code) return &kOps[i];
  return nullptr;
}

const OpInfo *op_by_name(const char *name) {
  for (size_t i = 0; i < kNumOps; ++i)
    if (!strcasecmp(kOps[i].name, name)) return &kOps[i];
  return nullptr;
}

const char *op_name(uint8_t code) {
  const OpInfo *o = op_by_code(code);
  return o ? o->name : nullptr;
}

const char *ui_name(uint8_t code) {
  for (size_t i = 0; i < kNumUiCodes; ++i)
    if (kUiCodes[i].code == code) return kUiCodes[i].name;
  return nullptr;
}

int ui_by_name(const char *name) {
  for (size_t i = 0; i < kNumUiCodes; ++i)
    if (!strcasecmp(kUiCodes[i].name, name)) return kUiCodes[i].code;
  // Gängige Namen von TV-Fernbedienungen
  static const CodeName alias[] = {{0x0D, "exit"}, {0x0D, "return"}, {0x09, "menu"}, {0x0A, "setup"},
                                   {0x00, "ok"},   {0x34, "source"}, {0x34, "input"}, {0x53, "guide"}};
  for (const CodeName &a : alias)
    if (!strcasecmp(a.name, name)) return a.code;
  return -1;
}

const char *abort_reason(uint8_t r) {
  static const char *n[] = {"unrecognized-opcode", "not-in-correct-mode", "cannot-provide-source",
                            "invalid-operand", "refused", "unable-to-determine"};
  return r < 6 ? n[r] : "unknown";
}

const char *power_status(int p) {
  switch (p) {
    case 0: return "on";
    case 1: return "standby";
    case 2: return "to-on";
    case 3: return "to-standby";
    default: return "unknown";
  }
}

const char *la_name(uint8_t la) {
  static const char *n[] = {"tv", "recorder1", "recorder2", "tuner1", "playback1", "audio",
                            "tuner2", "tuner3", "playback2", "recorder3", "tuner4", "playback3",
                            "backup1", "backup2", "specific", "broadcast"};
  return n[la & 0x0F];
}

const char *cec_version(uint8_t v) {
  switch (v) {
    case 0x01: return "1.2";
    case 0x02: return "1.2a";
    case 0x03: return "1.3";
    case 0x04: return "1.3a";
    case 0x05: return "1.4";
    case 0x06: return "2.0";
    default: return "unknown";
  }
}

// IEEE-OUIs gängiger CEC-Hersteller (Auswahl wie in libCEC)
const char *vendor_name(uint32_t id) {
  static const struct { uint32_t id; const char *name; } v[] = {
    {0x000039, "toshiba"}, {0x0000F0, "samsung"}, {0x0005CD, "denon"}, {0x000678, "marantz"},
    {0x000982, "loewe"}, {0x0009B0, "onkyo"}, {0x000CB8, "medion"}, {0x000CE7, "toshiba"},
    {0x0010FA, "apple"}, {0x001582, "pulse-eight"}, {0x001A11, "google"}, {0x0020C7, "akai"},
    {0x002467, "aoc"}, {0x008045, "panasonic"}, {0x00903E, "philips"}, {0x009053, "daewoo"},
    {0x00A0DE, "yamaha"}, {0x00D0D5, "grundig"}, {0x00E036, "pioneer"}, {0x00E091, "lg"},
    {0x08001F, "sharp"}, {0x080046, "sony"}, {0x18C086, "broadcom"}, {0x6B746D, "vizio"},
    {0x8065E9, "benq"}, {0x9C645E, "harman-kardon"},
  };
  for (auto &e : v)
    if (e.id == id) return e.name;
  return nullptr;
}

}  // namespace names
