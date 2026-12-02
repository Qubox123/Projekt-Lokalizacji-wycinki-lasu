#pragma once
#include "FreeRTOS.h"
typedef void (*TaskFunction_t)(void*);
typedef void* TaskHandle_t;
inline BaseType_t xTaskCreate(TaskFunction_t, const char*, std::uint32_t, void*, UBaseType_t,
                              TaskHandle_t*) { return pdPASS; }
inline void vTaskDelay(TickType_t) {}
