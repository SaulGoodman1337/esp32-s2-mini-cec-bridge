// Hardware-Abstraktion für den CEC-Bustreiber: One-Shot-Timer, deren Callbacks
// im Interrupt laufen (ESP32-S2: Timergruppe 0, ISR im IRAM, Level 2/3 bevorzugt).
// Damit hängt das Bit-Timing nicht an Tasks wie WLAN (Prio 23) oder esp_timer.
#pragma once
#include <stdint.h>

namespace cec_hal {

// Callback im ISR-Kontext; Rückgabe true = höher priorisierter Task wurde geweckt
typedef bool (*oneshot_cb_t)();

// id 0 oder 1; Rückgabe ESP-Fehlercode (0 = ok)
int oneshot_init(int id, oneshot_cb_t cb);
// Interrupt-Flags für weitere ISRs: Level 2/3 bevorzugt, sonst Level 1..3
int intr_flags(bool fallback);
void oneshot_start(int id, int64_t delay_us);     // ISR-fest, ersetzt laufenden Alarm
void oneshot_stop(int id);                        // ISR-fest

}  // namespace cec_hal
