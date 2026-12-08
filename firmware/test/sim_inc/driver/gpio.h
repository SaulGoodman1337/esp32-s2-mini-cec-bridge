#pragma once
#include "sim.h"
typedef int gpio_num_t;
enum { GPIO_MODE_INPUT_OUTPUT_OD=1 }; enum {GPIO_PULLUP_DISABLE, GPIO_PULLUP_ENABLE}; enum {GPIO_PULLDOWN_DISABLE}; enum {GPIO_INTR_ANYEDGE=3};
typedef struct { uint64_t pin_bit_mask; int mode; int pull_up_en; int pull_down_en; int intr_type; } gpio_config_t;
#define ESP_INTR_FLAG_LEVEL3 8
esp_err_t gpio_config(const gpio_config_t*);
esp_err_t gpio_install_isr_service(int);
esp_err_t gpio_isr_handler_add(gpio_num_t, void(*)(void*), void*);
