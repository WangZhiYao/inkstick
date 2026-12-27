#pragma once

// Minimal host stub for the FreeRTOS types used by app_event.cpp.

#include <cstdint>

typedef uint32_t TickType_t;
typedef unsigned int UBaseType_t;
typedef int BaseType_t;

#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define pdFAIL 0
#define portMAX_DELAY 0xFFFFFFFFU

typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define taskENTER_CRITICAL(lock) do { (void)(lock); } while (0)
#define taskEXIT_CRITICAL(lock) do { (void)(lock); } while (0)
