// Kennung im Firmware-Image, damit Updates nur passende Images annehmen.
// Jede Firmware dieses Repos enthält genau einen String "TVCEC-IMAGE:<art>;"
// (die Firmware muss ihn verwenden, sonst wirft ihn der Linker raus).
// ImageMarker durchsucht einen Upload-Datenstrom stückweise danach.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Nur in der jeweils eigenen Firmware verwenden:
#define TVCEC_IMAGE_BRIDGE "TVCEC-IMAGE:bridge;"
#define TVCEC_IMAGE_HIDFUZZ "TVCEC-IMAGE:hid-fuzz;"

class ImageMarker {
 public:
  void reset() {
    tail_len_ = 0;
    found_bridge_ = found_hidfuzz_ = false;
  }
  void feed(const uint8_t *d, size_t n) {
    // Über Blockgrenzen suchen: Ende des letzten Blocks + Anfang des neuen
    uint8_t buf[2 * kTail];
    while (n) {
      size_t take = n < kTail ? n : kTail;
      memcpy(buf, tail_, tail_len_);
      memcpy(buf + tail_len_, d, take);
      size_t len = tail_len_ + take;
      scan(buf, len);
      size_t keep = len < kTail ? len : kTail;
      memcpy(tail_, buf + len - keep, keep);
      tail_len_ = keep;
      d += take;
      n -= take;
    }
  }
  bool bridge() const { return found_bridge_; }
  bool hidfuzz() const { return found_hidfuzz_; }
  bool any() const { return found_bridge_ || found_hidfuzz_; }
  const char *kind() const { return found_bridge_ ? "bridge" : found_hidfuzz_ ? "hid-fuzz" : "unbekannt"; }

 private:
  static constexpr size_t kTail = 32;  // > Präfix + Art + ";"
  // Sucht "TVCEC-IMAGE:" und liest die Art bis ";". Die Vergleichsstrings stehen
  // einzeln im Code, damit die Kennung der jeweils anderen Firmware nicht als
  // Ganzes im eigenen Image landet.
  void scan(const uint8_t *b, size_t n) {
    static const char kPrefix[] = "TVCEC-IMAGE:";
    const size_t pl = sizeof(kPrefix) - 1;
    for (size_t i = 0; i + pl < n; ++i) {
      if (b[i] != 'T' || memcmp(b + i, kPrefix, pl)) continue;
      const uint8_t *k = b + i + pl;
      size_t rest = n - i - pl, kl = 0;
      while (kl < rest && kl < 16 && k[kl] != ';') ++kl;
      if (kl == rest || k[kl] != ';') continue;  // unvollständig oder kein Marker
      if (kl == 6 && !memcmp(k, "bridge", 6)) found_bridge_ = true;
      if (kl == 8 && !memcmp(k, "hid-fuzz", 8)) found_hidfuzz_ = true;
    }
  }
  uint8_t tail_[kTail];
  size_t tail_len_ = 0;
  bool found_bridge_ = false, found_hidfuzz_ = false;
};
