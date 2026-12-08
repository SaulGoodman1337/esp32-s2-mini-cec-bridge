#pragma once
#include <stdint.h>
#include <functional>
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_STATE 0x103
int64_t sim_now();
void sim_reg_write(uint32_t reg, uint32_t v);
uint32_t sim_reg_read(uint32_t reg);
void sim_run_until(int64_t t);
