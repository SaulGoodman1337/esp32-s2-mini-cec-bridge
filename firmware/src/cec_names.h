// Namen und Metadaten für den kompletten CEC-Befehlssatz (HDMI 1.4b + CEC 2.0).
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace names {

enum OpFlags : uint8_t {
  OPF_BROADCAST = 1,  // wird (auch) als Broadcast gesendet
  OPF_QUERY = 2,      // Anfrage mit definierter Antwort (reply)
  OPF_UNSAFE = 4,     // Seiteneffekt (Standby, Umschalten, Aufnahme ...): nie automatisch proben
};

struct OpInfo {
  uint8_t code;
  const char *name;
  uint8_t flags;
  uint8_t reply;        // erwarteter Antwort-Opcode bei OPF_QUERY
  uint8_t nargs;        // Anzahl Standard-Operanden für Probe/ask
  uint8_t args[2];      // Standard-Operanden
};

struct CodeName {
  uint8_t code;
  const char *name;
};

extern const OpInfo kOps[];
extern const size_t kNumOps;
extern const CodeName kUiCodes[];
extern const size_t kNumUiCodes;

const OpInfo *op_by_code(uint8_t code);
const OpInfo *op_by_name(const char *name);
const char *op_name(uint8_t code);              // nullptr wenn unbekannt
const char *ui_name(uint8_t code);              // nullptr wenn unbekannt
int ui_by_name(const char *name);               // -1 wenn unbekannt
const char *abort_reason(uint8_t r);
const char *power_status(int p);
const char *la_name(uint8_t la);                // "tv", "playback1", ...
const char *vendor_name(uint32_t id);           // nullptr wenn unbekannt
const char *cec_version(uint8_t v);

}  // namespace names
