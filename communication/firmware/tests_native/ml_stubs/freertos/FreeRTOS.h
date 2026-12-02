#pragma once
// Minimal FreeRTOS stand-ins for -fsyntax-only checks of the ML_DETECTOR path.
#include <cstdint>
typedef std::uint32_t TickType_t;
typedef int BaseType_t;
typedef unsigned UBaseType_t;
constexpr BaseType_t pdTRUE = 1, pdFALSE = 0, pdPASS = 1;
constexpr TickType_t portMAX_DELAY = 0xffffffffu;
constexpr TickType_t pdMS_TO_TICKS(std::uint32_t ms) { return ms; }
