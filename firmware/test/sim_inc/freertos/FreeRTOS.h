#pragma once
#include "sim.h"
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) (void)(m)
#define portEXIT_CRITICAL(m) (void)(m)
#define pdMS_TO_TICKS(x) (x)
#define pdTRUE 1
typedef int BaseType_t;
#define portENTER_CRITICAL_SAFE(m) (void)(m)
#define portEXIT_CRITICAL_SAFE(m) (void)(m)
#define pdFALSE 0
