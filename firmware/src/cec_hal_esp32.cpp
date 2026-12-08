#ifndef CEC_SIM
#include "cec_hal.h"

#include "driver/timer.h"
#include "esp_attr.h"
#include "esp_intr_alloc.h"

namespace cec_hal {
namespace {

struct Slot {
  timer_group_t group;
  timer_idx_t idx;
  oneshot_cb_t cb;
};
Slot g_slots[2] = {{TIMER_GROUP_0, TIMER_0, nullptr}, {TIMER_GROUP_0, TIMER_1, nullptr}};

constexpr uint64_t kFarAway = 1ull << 52;  // "gestoppt": Alarm in ferner Zukunft

bool IRAM_ATTR isr(void *arg) {
  Slot *s = static_cast<Slot *>(arg);
  return s->cb ? s->cb() : false;
}

}  // namespace

int intr_flags(bool fallback) {
  // Level 2/3 liegen über WLAN und Systimer (Level 1). Freie Level-3-Vektoren
  // sind auf dem S2 knapp, deshalb nie nur Level 3 verlangen.
  return ESP_INTR_FLAG_IRAM | (fallback ? ESP_INTR_FLAG_LOWMED : (ESP_INTR_FLAG_LEVEL2 | ESP_INTR_FLAG_LEVEL3));
}

int oneshot_init(int id, oneshot_cb_t cb) {
  if (id < 0 || id > 1) return ESP_ERR_INVALID_ARG;
  Slot &s = g_slots[id];
  s.cb = cb;
  timer_config_t c = {};
  c.divider = 80;  // APB 80 MHz -> 1 µs pro Tick
  c.counter_dir = TIMER_COUNT_UP;
  c.counter_en = TIMER_PAUSE;
  c.alarm_en = TIMER_ALARM_EN;
  c.auto_reload = TIMER_AUTORELOAD_DIS;
  c.intr_type = TIMER_INTR_LEVEL;
  esp_err_t e = timer_init(s.group, s.idx, &c);
  if (e != ESP_OK) return e;
  timer_set_counter_value(s.group, s.idx, 0);
  timer_set_alarm_value(s.group, s.idx, kFarAway);
  e = timer_isr_callback_add(s.group, s.idx, isr, &s, intr_flags(false));
  if (e != ESP_OK) e = timer_isr_callback_add(s.group, s.idx, isr, &s, intr_flags(true));
  if (e != ESP_OK) return e;
  return timer_start(s.group, s.idx);
}

void IRAM_ATTR oneshot_start(int id, int64_t delay_us) {
  Slot &s = g_slots[id];
  if (delay_us < 2) delay_us = 2;
  uint64_t now = timer_group_get_counter_value_in_isr(s.group, s.idx);
  timer_group_set_alarm_value_in_isr(s.group, s.idx, now + (uint64_t)delay_us);
  timer_group_enable_alarm_in_isr(s.group, s.idx);
}

void IRAM_ATTR oneshot_stop(int id) {
  Slot &s = g_slots[id];
  uint64_t now = timer_group_get_counter_value_in_isr(s.group, s.idx);
  timer_group_set_alarm_value_in_isr(s.group, s.idx, now + kFarAway);
}

}  // namespace cec_hal
#endif
