// PC stand-in for ESP-IDF's heap_caps (mitra_motion.h keeps drawing lines in PSRAM on the head)
#pragma once
#include <cstdlib>
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
inline void* heap_caps_malloc(size_t n, unsigned) { return malloc(n); }
inline void heap_caps_free(void* p) { free(p); }
