// CPU load per core and the busiest tasks (2026-12-24, open item "core use"), from FreeRTOS run-time stats (enabled in
// sdkconfig.defaults). Log() is called once a minute next to MitraHeap (mitra_eyes.h):
//   MitraCpu: core0 41% core1 18% | audio_afe 25% opus_codec 9% ...    (last minute; task % = of one core)
// and after 5 minutes (then every 30) every task's unused stack (high-water mark, bytes): MitraStack: name free ...
// Stacks with a lot left over are where internal RAM can be won (open item: lowest free internal heap 6.4 KB).
#pragma once

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <string>
#include <vector>

class MitraCpu {
public:
    void Log() {
        UBaseType_t cap = uxTaskGetNumberOfTasks() + 8;
        auto* st = (TaskStatus_t*)heap_caps_malloc(cap * sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM);
        if (!st) return;
        configRUN_TIME_COUNTER_TYPE total = 0;
        UBaseType_t n = uxTaskGetSystemState(st, cap, &total);

        if (++calls_ % 30 == 5) {                     // after a few minutes of use: high-water marks mean something
            std::vector<TaskStatus_t*> by_free;
            for (UBaseType_t i = 0; i < n; i++) by_free.push_back(&st[i]);
            std::sort(by_free.begin(), by_free.end(),
                      [](auto a, auto b) { return a->usStackHighWaterMark > b->usStackHighWaterMark; });
            std::string line;
            for (size_t i = 0; i < by_free.size(); i++) {
                line += by_free[i]->pcTaskName;
                line += " " + std::to_string((unsigned)by_free[i]->usStackHighWaterMark) + "  ";
                if (i % 8 == 7 || i + 1 == by_free.size()) {
                    ESP_LOGI("MitraStack", "free stack (bytes): %s", line.c_str());
                    line.clear();
                }
            }
        }

        if (prev_total_ && total > prev_total_) {
            uint64_t dt = total - prev_total_;
            TaskHandle_t idle[2] = {xTaskGetIdleTaskHandleForCore(0), xTaskGetIdleTaskHandleForCore(1)};
            uint64_t idle_d[2] = {0, 0};
            std::vector<std::pair<uint64_t, const char*>> busy;
            for (UBaseType_t i = 0; i < n; i++) {
                uint64_t d = st[i].ulRunTimeCounter - Prev(st[i].xHandle, st[i].ulRunTimeCounter);
                if (st[i].xHandle == idle[0]) idle_d[0] = d;
                else if (st[i].xHandle == idle[1]) idle_d[1] = d;
                else busy.push_back({d, st[i].pcTaskName});
            }
            std::sort(busy.begin(), busy.end(), [](auto& a, auto& b) { return a.first > b.first; });
            std::string top;
            for (size_t i = 0; i < busy.size() && i < 6; i++) {
                top += busy[i].second;
                top += " " + std::to_string((unsigned)(busy[i].first * 100 / dt)) + "%  ";
            }
            ESP_LOGI("MitraCpu", "core0 %u%% core1 %u%% | %s", Load(idle_d[0], dt), Load(idle_d[1], dt), top.c_str());
        }

        prev_.clear();
        for (UBaseType_t i = 0; i < n; i++) prev_.push_back({st[i].xHandle, st[i].ulRunTimeCounter});
        prev_total_ = total;
        heap_caps_free(st);
    }

private:
    struct Snap {
        TaskHandle_t h;
        configRUN_TIME_COUNTER_TYPE t;
    };
    std::vector<Snap> prev_;
    configRUN_TIME_COUNTER_TYPE prev_total_ = 0;
    unsigned calls_ = 0;

    // a task started since the last call: all its time counts
    configRUN_TIME_COUNTER_TYPE Prev(TaskHandle_t h, configRUN_TIME_COUNTER_TYPE now) const {
        for (auto& s : prev_)
            if (s.h == h) return s.t <= now ? s.t : now;
        return 0;
    }
    static unsigned Load(uint64_t idle, uint64_t dt) { return idle >= dt ? 0 : (unsigned)(100 - idle * 100 / dt); }
};
