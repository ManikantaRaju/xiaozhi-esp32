// Find the voice server's PC on the local network, so no PC address is built in (DHCP moved the PC .5 -> .8 -> .4
// -> .7 and the router would not keep a reservation; mDNS by name failed: Windows does not answer lwIP's simple
// ".local" query, 2026-12-18).
//
// When Wi-Fi gets an address: UDP broadcast "MITRA-DISCOVER" to port 19001, up to 5 tries; the PC answers
// "MITRA-SERVER" (MitraByj head/server/local_whisper/server.py, which runs on the PC anyway). The answer's source
// address is the PC: saved as Xiaozhi's OTA URL (NVS "wifi" / "ota_url", read by Ota::GetCheckVersionUrl before every
// version check). The server then hands out ws://<that address>:8000 (patched ota_handler.py, "{host}").
// No answer: the saved URL (last PC found) or CONFIG_OTA_URL stays. If the first version check runs before the
// answer, Xiaozhi's retry (10 s later) uses the new address.
#pragma once

#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>
#include <atomic>
#include <cstring>
#include <string>
#include "settings.h"

class MitraDiscover {
public:
    static constexpr int PORT = 19001;

    static void Start() {
        esp_err_t r = esp_event_loop_create_default();
        if (r != ESP_OK && r != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "no event loop: %s", esp_err_to_name(r));
            return;
        }
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &OnGotIp, nullptr, nullptr);
    }

private:
    static constexpr const char* TAG = "MitraDiscover";

    static void OnGotIp(void*, esp_event_base_t, int32_t, void*) {
        // not in the event loop's task: the search waits for answers. One search at a time (Wi-Fi reconnects
        // send this event again).
        static std::atomic<bool> busy{false};
        if (busy.exchange(true)) return;
        xTaskCreate([](void*) { Search(); busy = false; vTaskDelete(nullptr); }, "mitra_find", 4096, nullptr, 3, nullptr);
    }

    static void Search() {
        int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s < 0) { ESP_LOGW(TAG, "no socket"); return; }
        int yes = 1;
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
        timeval tv = {0, 700 * 1000};
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        sockaddr_in to = {};
        to.sin_family = AF_INET;
        to.sin_port = htons(PORT);
        to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        static const char kAsk[] = "MITRA-DISCOVER";
        // 5 quick tries, then one every 10 s for 30 min: the PC's answering service may start after the head
        // (2026-12-23: the PC had restarted, nobody answered, and the head kept its old address with growing retries)
        std::string found;
        bool late = false;
        for (int i = 0; i < 5 + 180 && found.empty(); i++) {
            if (i >= 5) {
                if (i == 5) ESP_LOGW(TAG, "no answer yet on UDP %d: asking again every 10 s", PORT);
                late = true;
                vTaskDelay(pdMS_TO_TICKS(10000));
            }
            sendto(s, kAsk, sizeof(kAsk) - 1, 0, (sockaddr*)&to, sizeof(to));
            for (int k = 0; k < 3 && found.empty(); k++) {      // skip any other packet (e.g. our own broadcast)
                char buf[32];
                sockaddr_in from = {};
                socklen_t fl = sizeof(from);
                int n = recvfrom(s, buf, sizeof(buf) - 1, 0, (sockaddr*)&from, &fl);
                if (n <= 0) break;                               // timeout: ask again
                buf[n] = 0;
                if (!strncmp(buf, "MITRA-SERVER", 12)) {
                    char ip[16];
                    inet_ntoa_r(from.sin_addr, ip, sizeof(ip));
                    found = ip;
                }
            }
        }
        close(s);
        if (found.empty()) {
            ESP_LOGW(TAG, "no answer on UDP %d: is head/server/local_whisper/server.py running on the PC? "
                          "(keeping the saved / built-in server address)", PORT);
            return;
        }
        std::string url = "http://" + found + ":8003/xiaozhi/ota/";
        bool changed = false;
        {
            Settings settings("wifi", true);
            changed = settings.GetString("ota_url") != url;
            if (changed) settings.SetString("ota_url", url);
        }                                                        // (saved when Settings closes)
        if (!changed) {
            ESP_LOGI(TAG, "voice server at %s (as saved)", found.c_str());
            return;
        }
        ESP_LOGI(TAG, "voice server found at %s (saved: %s)", found.c_str(), url.c_str());
        if (late) {
            // found only after the quick tries: the version check has been failing on the old address and now waits
            // minutes between tries (Xiaozhi doubles the wait, gives up after 10). Never connected with the old
            // address, so nothing is lost: restart and use the new one at once.
            ESP_LOGW(TAG, "restarting to connect to the new address");
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
    }
};
