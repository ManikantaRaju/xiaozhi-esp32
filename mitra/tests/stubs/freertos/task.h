#pragma once
inline void vTaskDelay(int) {}
typedef void (*TaskFunction_t)(void*);
inline int xTaskCreatePinnedToCore(TaskFunction_t, const char*, int, void*, int, void*, int) { return 1; }
