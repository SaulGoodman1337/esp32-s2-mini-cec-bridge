#include "cec_bus.h"
#include "cec_hal.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_intr_alloc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

namespace cec {
namespace {

// ---- Zeiten nach HDMI 1.4b, CEC-Teil, Kap. 5.2 (alle Werte in µs) ----------
constexpr int64_t kStartLow = 3700;     // 3500..3900
constexpr int64_t kStartTotal = 4500;   // 4300..4700
constexpr int64_t kBitTotal = 2400;     // 2050..2750
constexpr int64_t kOneLow = 600;        // 400..800
constexpr int64_t kZeroLow = 1500;      // 1300..1700
constexpr int64_t kSample = 1050;       // 850..1250 (sicherer Abtastpunkt)
constexpr int64_t kTxSyncWindow = 250;  // max. Vorlauf eines fremden Bitbeginns

// Empfangstoleranzen (großzügiger als die Spec, wie in den Spec-Hinweisen für
// Follower empfohlen)
constexpr int64_t kRxStartLowMin = 3400, kRxStartLowMax = 4100;
constexpr int64_t kRxBitLowMin = 250, kRxBitLowMax = 2050;
constexpr int64_t kRxOneZeroSplit = 1050;
constexpr int64_t kRxMaxBitPeriod = 3600;    // Falling-to-Falling innerhalb eines Frames
constexpr int64_t kRxMaxStartPeriod = 5200;  // Startbit-Fall bis erstes Datenbit

// Signalfreizeiten in Bitperioden (Spec 5.2.3)
constexpr int kFreeRetry = 3;      // Wiederholung nach fehlgeschlagenem Versuch
constexpr int kFreeNewInit = 5;    // neuer Initiator
constexpr int kFreeNextFrame = 7;  // derselbe Initiator, nächster Frame

int g_gpio = -1;
uint32_t g_mask = 0;
volatile uint8_t g_la = kUnregistered;
portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
Stats g_stats;

// ---- Leitung ----------------------------------------------------------------
inline void IRAM_ATTR drive_low() { REG_WRITE(GPIO_OUT_W1TC_REG, g_mask); }
inline void IRAM_ATTR release() { REG_WRITE(GPIO_OUT_W1TS_REG, g_mask); }
inline bool IRAM_ATTR read_line() { return (REG_READ(GPIO_IN_REG) & g_mask) != 0; }

volatile int64_t g_last_edge = 0;   // Zeit der letzten Flanke (beliebig)
volatile bool g_level = true;       // zuletzt gesehener Pegel

// ---- Empfang ----------------------------------------------------------------
constexpr int kRxQueue = 32;
Frame g_rxq[kRxQueue];
volatile uint8_t g_rxq_head = 0, g_rxq_tail = 0;  // SPSC: ISR schreibt head

struct RxState {
  bool active;
  int64_t t_fall;
  uint8_t buf[kMaxFrame];
  uint8_t len;
  uint8_t bitpos;   // 0..7 Daten, 8 EOM, 9 ACK
  uint8_t byte;
  bool eom;
  bool should_ack;
  bool directed;
  bool nack;
  bool echo;
};
RxState g_rx;

volatile bool g_ack_driving = false;

// ---- Senden -----------------------------------------------------------------
enum class TxPhase : uint8_t { StartRelease, BitLow, ReleaseOne, Sample, ReleaseZero };

volatile bool g_tx_active = false;
struct TxState {
  uint8_t data[kMaxFrame];
  uint8_t len;
  bool broadcast;
  uint16_t idx;       // globaler Bitindex: Block = idx/10, Position = idx%10
  int64_t t0;         // Beginn des aktuellen Bits
  TxPhase phase;
  TxResult result;
};
TxState g_tx;
// Ein Hardware-Timer für ACK-Freigabe und Sende-Zustandsmaschine: beides kann
// nie gleichzeitig laufen (gesendet wird erst, wenn kein ACK mehr gehalten wird;
// während eigener Frames wird nicht geACKt). Spart einen Interrupt-Vektor.
constexpr int kTimer = 0;
bool g_ready = false;
const char *g_err_step = "not-started";
int g_err_code = 0;
bool g_tx_woken = false;  // xSemaphoreGiveFromISR hat einen Task geweckt
SemaphoreHandle_t g_tx_done = nullptr;
int64_t g_last_tx_end = 0;

void IRAM_ATTR rx_push(bool partial = false);

// Ein fremder Frame, den der Initiator nach einem nicht bestätigten Block sauber
// abgebrochen hat (typisch: Directed-Frame an eine Adresse, die niemand ACKt).
// Wird als Teil-Frame gemeldet, damit der Monitor auch solche Ziele sieht.
inline bool IRAM_ATTR rx_is_clean_nack_stop() {
  return g_rx.active && g_rx.len >= 1 && g_rx.bitpos == 0 && g_rx.nack && !g_rx.echo;
}

void IRAM_ATTR rx_abort() {
  if (g_rx.active) {
    if (rx_is_clean_nack_stop()) rx_push(true);
    else g_stats.rx_errors++;
  }
  g_rx.active = false;
}

void IRAM_ATTR rx_push(bool partial) {
  uint8_t next = (g_rxq_head + 1) % kRxQueue;
  if (next == g_rxq_tail) {
    g_stats.rx_overflow++;
    return;
  }
  Frame &f = g_rxq[g_rxq_head];
  f.len = g_rx.len;
  memcpy(f.data, g_rx.buf, g_rx.len);
  f.echo = g_rx.echo;
  f.nack = g_rx.nack;
  f.partial = partial;
  g_rxq_head = next;
  g_stats.rx_frames++;
}

void IRAM_ATTR gpio_isr(void *) {
  int64_t now = esp_timer_get_time();
  bool level = read_line();
  g_last_edge = now;
  if (level == g_level) return;  // Prellen/zusammengefasste Flanken
  g_level = level;

  if (!level) {
    // ---- fallende Flanke: Beginn eines Bits ----
    if (g_rx.active) {
      // Direkt nach dem Startbit ist die Periode 4,5 ms, danach 2,4 ms
      bool after_start = g_rx.len == 0 && g_rx.bitpos == 0;
      if ((now - g_rx.t_fall) > (after_start ? kRxMaxStartPeriod : kRxMaxBitPeriod)) rx_abort();
    }
    g_rx.t_fall = now;
    if (g_rx.active && g_rx.bitpos == 9 && g_rx.should_ack && !g_tx_active) {
      // Follower-ACK: logische 0 erzeugen, also bis t_fall + 1,5 ms low halten
      drive_low();
      g_ack_driving = true;
      g_stats.acks_sent++;
      int64_t d = kZeroLow - (esp_timer_get_time() - now);
      cec_hal::oneshot_start(kTimer, d > 50 ? d : 50);
    }
    return;
  }

  // ---- steigende Flanke: Low-Dauer auswerten ----
  int64_t low = now - g_rx.t_fall;
  if (low >= kRxStartLowMin && low <= kRxStartLowMax) {
    if (g_rx.active) rx_abort();  // neuer Start mitten im Frame (z. B. Wiederholung nach NACK)
    g_rx.active = true;
    g_rx.len = 0;
    g_rx.bitpos = 0;
    g_rx.byte = 0;
    g_rx.should_ack = false;
    g_rx.directed = false;
    g_rx.nack = false;
    g_rx.echo = g_tx_active;
    return;
  }
  if (!g_rx.active) return;
  if (low < kRxBitLowMin || low > kRxBitLowMax) {
    rx_abort();
    return;
  }
  uint8_t bit = low < kRxOneZeroSplit ? 1 : 0;

  if (g_rx.bitpos < 8) {
    g_rx.byte = (g_rx.byte << 1) | bit;
    if (++g_rx.bitpos == 8) {
      if (g_rx.len >= kMaxFrame) {
        rx_abort();
        return;
      }
      g_rx.buf[g_rx.len++] = g_rx.byte;
      if (g_rx.len == 1) {
        uint8_t dest = g_rx.byte & 0x0F;
        g_rx.directed = dest != 0x0F;
        g_rx.should_ack = g_rx.directed && dest == g_la && g_la != kUnregistered;
      }
    }
  } else if (g_rx.bitpos == 8) {
    g_rx.eom = bit;
    g_rx.bitpos = 9;
  } else {
    // ACK-Bit: directed 0 = bestätigt, broadcast 0 = abgelehnt
    if (g_rx.directed ? bit == 1 : bit == 0) g_rx.nack = true;
    g_rx.bitpos = 0;
    g_rx.byte = 0;
    if (g_rx.eom) {
      rx_push();
      g_rx.active = false;
    } else if (g_rx.len >= kMaxFrame) {
      rx_abort();
    }
  }
}

bool IRAM_ATTR ack_timer_cb() {
  release();
  g_ack_driving = false;
  return false;
}

// ---- Sende-Zustandsmaschine (läuft im Timer-Interrupt) -----------------------
inline uint8_t IRAM_ATTR tx_bit(uint16_t idx) {
  uint8_t block = idx / 10, pos = idx % 10;
  if (pos < 8) return (g_tx.data[block] >> (7 - pos)) & 1;
  if (pos == 8) return block == g_tx.len - 1 ? 1 : 0;  // EOM
  return 1;                                            // ACK-Bit: Initiator sendet 1
}

void IRAM_ATTR tx_schedule(int64_t at, TxPhase next) {
  g_tx.phase = next;
  cec_hal::oneshot_start(kTimer, at - esp_timer_get_time());
}

void IRAM_ATTR tx_finish(TxResult r) {
  release();
  if (r == TxResult::ArbLost || r == TxResult::LineError) {
    // Der laufende Frame gehört einem anderen Initiator: kein Echo
    portENTER_CRITICAL_SAFE(&g_mux);
    g_rx.echo = false;
    portEXIT_CRITICAL_SAFE(&g_mux);
  }
  g_tx.result = r;
  g_last_tx_end = esp_timer_get_time();
  g_tx_active = false;
  BaseType_t woken = pdFALSE;
  xSemaphoreGiveFromISR(g_tx_done, &woken);
  if (woken == pdTRUE) g_tx_woken = true;
}

void IRAM_ATTR tx_next_bit() {
  uint16_t total = g_tx.len * 10;
  if (++g_tx.idx >= total) {
    tx_finish(TxResult::Ok);
    return;
  }
  tx_schedule(g_tx.t0 + kBitTotal, TxPhase::BitLow);
}

void IRAM_ATTR tx_step();

bool IRAM_ATTR timer_cb() {
  if (g_ack_driving) return ack_timer_cb();
  g_tx_woken = false;
  tx_step();
  return g_tx_woken;
}

void IRAM_ATTR tx_step() {
  switch (g_tx.phase) {
    case TxPhase::StartRelease:
      release();
      g_tx.idx = 0;
      tx_schedule(g_tx.t0 + kStartTotal, TxPhase::BitLow);
      break;

    case TxPhase::BitLow: {
      // Ein zweiter Initiator, der wenige µs vor uns gestartet ist, beginnt
      // seine Bits auch etwas früher. Liegt die fallende Flanke erst kurz
      // zurück, synchronisieren wir uns darauf (wie CEC-Controller in Hardware);
      // ist die Leitung schon länger low, ist das ein Leitungsfehler.
      portENTER_CRITICAL_SAFE(&g_mux);
      int64_t now = esp_timer_get_time();
      bool sync_ok = true;
      if (read_line()) {
        g_tx.t0 = now;
      } else if (now - g_rx.t_fall < kTxSyncWindow) {
        g_tx.t0 = g_rx.t_fall;
      } else {
        sync_ok = false;
      }
      if (sync_ok) drive_low();
      portEXIT_CRITICAL_SAFE(&g_mux);
      if (!sync_ok) {
        tx_finish(TxResult::LineError);
        return;
      }
      if (tx_bit(g_tx.idx))
        tx_schedule(g_tx.t0 + kOneLow, TxPhase::ReleaseOne);
      else
        tx_schedule(g_tx.t0 + kZeroLow, TxPhase::ReleaseZero);
      break;
    }

    case TxPhase::ReleaseOne:
      release();
      tx_schedule(g_tx.t0 + kSample, TxPhase::Sample);
      break;

    case TxPhase::ReleaseZero:
      release();
      tx_next_bit();
      break;

    case TxPhase::Sample: {
      bool high = read_line();
      uint8_t pos = g_tx.idx % 10;
      if (pos == 9) {
        bool ok = g_tx.broadcast ? high : !high;
        if (!ok) {
          tx_finish(TxResult::Nack);
          return;
        }
      } else if (!high) {
        // Wir senden 1, jemand anderes 0
        if (g_tx.idx < 8) {
          tx_finish(TxResult::ArbLost);
        } else {
          tx_finish(TxResult::LineError);
        }
        return;
      }
      tx_next_bit();
      break;
    }
  }
}

// Wartet, bis die Leitung `bits` Bitperioden ununterbrochen high war, und
// startet dann atomar das Startbit. false bei Timeout.
bool wait_free_and_start(int bits, uint32_t timeout_ms) {
  int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
  int64_t need = (int64_t)bits * kBitTotal;
  for (;;) {
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&g_mux);
    bool free_ = read_line() && !g_ack_driving && (now - g_last_edge) >= need;
    if (free_) {
      g_tx_active = true;
      drive_low();
      g_tx.t0 = esp_timer_get_time();
    }
    portEXIT_CRITICAL(&g_mux);
    if (free_) return true;
    if (now > deadline) return false;
    int64_t remain = need - (now - g_last_edge);
    if (remain > 2000)
      vTaskDelay(1);
    else
      taskYIELD();
  }
}

}  // namespace

const char *tx_result_name(TxResult r) {
  switch (r) {
    case TxResult::Ok: return "ok";
    case TxResult::Nack: return "nack";
    case TxResult::ArbLost: return "arbitration-lost";
    case TxResult::LineError: return "line-error";
    case TxResult::Busy: return "busy";
    case TxResult::Timeout: return "timeout";
    case TxResult::NotReady: return "cec-not-ready";
  }
  return "?";
}

// Initialisierung in Stufen; bei Fehler kann begin() später erneut aufgerufen
// werden und macht beim fehlgeschlagenen Schritt weiter.
bool begin(int gpio, bool pullup) {
  static int stage = 0;
  auto fail = [](const char *step, int code) {
    g_err_step = step;
    g_err_code = code;
    return false;
  };
  if (g_ready) return true;
  if (gpio < 0 || gpio > 31) return fail("bad-gpio", gpio);
  if (stage == 0) {
    g_gpio = gpio;
    g_mask = 1u << gpio;
    memset(&g_rx, 0, sizeof(g_rx));
    memset(&g_stats, 0, sizeof(g_stats));
    release();  // Ausgangsregister auf 1 = loslassen, bevor der Pin Ausgang wird
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ull << gpio;
    cfg.mode = GPIO_MODE_INPUT_OUTPUT_OD;
    cfg.pull_up_en = pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_ANYEDGE;
    esp_err_t e = gpio_config(&cfg);
    if (e != ESP_OK) return fail("gpio-config", e);
    release();
    g_tx_done = xSemaphoreCreateBinary();
    if (!g_tx_done) return fail("semaphore", 0);
    stage = 1;
  }
  if (stage == 1) {
    int e = cec_hal::oneshot_init(kTimer, &timer_cb);
    if (e != 0) return fail("timer", e);
    stage = 2;
  }
  if (stage == 2) {
    g_level = read_line();
    g_last_edge = esp_timer_get_time();
    esp_err_t e = gpio_install_isr_service(cec_hal::intr_flags(false));
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) e = gpio_install_isr_service(cec_hal::intr_flags(true));
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) return fail("gpio-isr-service", e);  // INVALID_STATE: schon da
    stage = 3;
  }
  if (stage == 3) {
    esp_err_t e = gpio_isr_handler_add((gpio_num_t)gpio, gpio_isr, nullptr);
    if (e != ESP_OK) return fail("gpio-isr-handler", e);
    stage = 4;
  }
  g_ready = true;
  g_err_step = "ok";
  g_err_code = 0;
  return true;
}

bool ready() { return g_ready; }

const char *init_error(int *code) {
  if (code) *code = g_err_code;
  return g_err_step;
}

void set_logical_address(uint8_t la) { g_la = la & 0x0F; }
uint8_t logical_address() { return g_la; }

bool receive(Frame &out) {
  if (g_rxq_tail == g_rxq_head) return false;
  out = g_rxq[g_rxq_tail];
  g_rxq_tail = (g_rxq_tail + 1) % kRxQueue;
  return true;
}

TxResult transmit(const uint8_t *data, size_t len, uint8_t retries) {
  if (!g_ready) return TxResult::NotReady;
  if (len < 1 || len > kMaxFrame) return TxResult::LineError;
  memcpy(g_tx.data, data, len);
  g_tx.len = len;
  g_tx.broadcast = (data[0] & 0x0F) == 0x0F;

  // Neuer Frame direkt nach eigenem Frame: 7 Bitperioden, sonst 5
  int free_bits = (esp_timer_get_time() - g_last_tx_end) < 7 * kBitTotal + 5000 ? kFreeNextFrame
                                                                                : kFreeNewInit;
  TxResult r = TxResult::Busy;
  for (int attempt = 0; attempt <= retries; ++attempt) {
    xSemaphoreTake(g_tx_done, 0);  // evtl. alten Zustand verwerfen
    if (!wait_free_and_start(free_bits, 1000)) {
      r = TxResult::Busy;
      break;
    }
    // Startbit läuft schon (wait_free_and_start hat low gezogen)
    tx_schedule(g_tx.t0 + kStartLow, TxPhase::StartRelease);
    if (xSemaphoreTake(g_tx_done, pdMS_TO_TICKS(700)) != pdTRUE) {
      cec_hal::oneshot_stop(kTimer);
      release();
      g_tx_active = false;
      r = TxResult::Timeout;
      break;
    }
    r = g_tx.result;
    switch (r) {
      case TxResult::Ok:
        g_stats.tx_frames++;
        return r;
      case TxResult::Nack:
        g_stats.tx_nack++;
        free_bits = kFreeRetry;
        break;
      case TxResult::ArbLost:
        g_stats.tx_arb_lost++;
        free_bits = kFreeNewInit;
        break;
      default:
        g_stats.tx_errors++;
        free_bits = kFreeRetry;
        break;
    }
  }
  if (r == TxResult::Busy || r == TxResult::Timeout) g_stats.tx_errors++;
  return r;
}

void service() {
  if (!g_ready) return;
  int64_t now = esp_timer_get_time();
  portENTER_CRITICAL(&g_mux);
  if (g_rx.active && (now - g_last_edge) > kRxMaxBitPeriod + 1000) rx_abort();
  portEXIT_CRITICAL(&g_mux);
}

bool line_high() { return g_ready && read_line(); }

uint32_t line_low_for_us() {
  if (!g_ready || read_line()) return 0;
  return (uint32_t)(esp_timer_get_time() - g_last_edge);
}

Stats stats() {
  Stats s;
  portENTER_CRITICAL(&g_mux);
  s = g_stats;
  portEXIT_CRITICAL(&g_mux);
  return s;
}

}  // namespace cec
