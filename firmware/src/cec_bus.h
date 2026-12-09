// HDMI-CEC Bitbang auf einem einzelnen Open-Drain-GPIO (ESP32-S2).
//
// Empfang: GPIO-Interrupt auf beide Flanken, Low-Dauer jeder Flanke wird in
// Start-/0-/1-Bit klassifiziert. Ist der ESP Ziel eines direkt adressierten
// Frames, zieht der Interrupt in der ACK-Bitzeit sofort auf Low und ein
// esp_timer gibt die Leitung nach 1,5 ms wieder frei.
//
// Senden: Zustandsmaschine auf einem esp_timer (Low ziehen, loslassen,
// abtasten). Der Empfangspfad dekodiert dabei mit (Echo); verliert der ESP die
// Arbitrierung, hört er einfach auf zu treiben und der Empfänger dekodiert den
// Frame des Gewinners weiter.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace cec {

constexpr size_t kMaxFrame = 16;        // 1 Header + 15 Datenbytes (CEC-Maximum)
constexpr uint8_t kUnregistered = 0x0F; // logische Adresse 15 = unregistriert/Broadcast

struct Frame {
  uint8_t len;               // Anzahl Bytes inkl. Header
  uint8_t data[kMaxFrame];
  bool echo;                 // vom ESP selbst gesendet
  bool nack;                 // directed: kein Follower-ACK; broadcast: abgelehnt
  bool partial;              // vom Initiator nach NACK abgebrochen (nur fremde Frames)
};

enum class TxResult : uint8_t {
  Ok,        // gesendet und bestätigt
  Nack,      // nicht bestätigt (nach allen Wiederholungen)
  ArbLost,   // Arbitrierung immer wieder verloren
  LineError, // Leitung wich außerhalb der Arbitrierung ab
  Busy,      // Leitung wurde nicht frei
  Timeout,   // interner Fehler: Zustandsmaschine hängt
  NotReady,  // begin() war (noch) nicht erfolgreich
};

const char *tx_result_name(TxResult r);

struct Stats {
  uint32_t rx_frames;
  uint32_t rx_errors;     // ungültige Bitzeiten, abgebrochene Frames
  uint32_t rx_overflow;   // Empfangspuffer voll
  uint32_t tx_frames;
  uint32_t tx_nack;
  uint32_t tx_arb_lost;
  uint32_t tx_errors;
  uint32_t acks_sent;
};

// gpio: 0..31 (direkter Registerzugriff). pullup: interner Pull-up (~45 kΩ).
// Darf nach einem Fehler erneut aufgerufen werden.
bool begin(int gpio, bool pullup);
bool ready();
// Fehlgeschlagener Initialisierungsschritt und ESP-Fehlercode
const char *init_error(int *code);

void set_logical_address(uint8_t la);
uint8_t logical_address();

// Nicht blockierend. true, wenn ein Frame abgeholt wurde.
bool receive(Frame &out);

// Blockiert bis zum Ende (max. ca. 0,5 s pro Versuch). retries = zusätzliche
// Versuche nach NACK/Arbitrierungsverlust/Leitungsfehler (Spec: max. 5).
TxResult transmit(const uint8_t *data, size_t len, uint8_t retries);

// Aus loop() aufrufen: räumt halbe Frames nach Timeout ab.
void service();

bool line_high();
// Mikrosekunden, seit denen die Leitung ununterbrochen low ist (0 wenn high).
uint32_t line_low_for_us();
Stats stats();

}  // namespace cec
