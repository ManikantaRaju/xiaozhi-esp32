// PC stand-in for ESP-IDF's FreeRTOS additions (mitra_motion.h puts its task's stack in PSRAM on the head)
#pragma once
#include "freertos/task.h"
#ifndef pdPASS
#define pdPASS 1
#endif
inline int xTaskCreatePinnedToCoreWithCaps(TaskFunction_t, const char*, int, void*, int, void*, int, unsigned) {
    return pdPASS;
}
