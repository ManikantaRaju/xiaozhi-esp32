// Mitra head camera (2026-12-25, camera review phase 2): the board's OV2640, switched on ONLY for a photo.
// Xiaozhi's Esp32Camera keeps the driver running: ~37 KB of internal RAM gone for good (MEASURED 2026-12-25: free
// internal heap during a conversation 52 KB -> 15 KB, and the photo upload then failed with a TCP send error).
// Here Capture() starts the camera, lets the auto exposure settle for a few frames, copies the JPEG to PSRAM and stops
// the camera again; Explain() uploads that copy (multipart POST, as Esp32Camera) to the server, which saves it
// (MitraByj head/server/patched/vision_handler.py). Used by Xiaozhi's self.camera.take_photo tool, hidden from the LLM.
#pragma once

#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <cstring>
#include <string>

#include "board.h"
#include "camera.h"
#include "config.h"
#include "mitra_diag.h"
#include "system_info.h"

class MitraCamera : public Camera {
public:
    ~MitraCamera() override { free(jpeg_); }

    void SetExplainUrl(const std::string& url, const std::string& token) override { url_ = url; token_ = token; }
    bool SetHMirror(bool enabled) override { hmirror_ = enabled; return true; }
    bool SetVFlip(bool enabled) override { vflip_ = enabled; return true; }

    bool Capture() override {
        int64_t t0 = esp_timer_get_time();
        free(jpeg_);
        jpeg_ = nullptr;
        len_ = 0;
        camera_config_t c = {};
        c.pin_d0 = CAMERA_PIN_D0; c.pin_d1 = CAMERA_PIN_D1; c.pin_d2 = CAMERA_PIN_D2; c.pin_d3 = CAMERA_PIN_D3;
        c.pin_d4 = CAMERA_PIN_D4; c.pin_d5 = CAMERA_PIN_D5; c.pin_d6 = CAMERA_PIN_D6; c.pin_d7 = CAMERA_PIN_D7;
        c.pin_xclk = CAMERA_PIN_XCLK; c.pin_pclk = CAMERA_PIN_PCLK; c.pin_vsync = CAMERA_PIN_VSYNC;
        c.pin_href = CAMERA_PIN_HREF; c.pin_sccb_sda = CAMERA_PIN_SIOD; c.pin_sccb_scl = CAMERA_PIN_SIOC;
        c.sccb_i2c_port = 1;
        c.pin_pwdn = GPIO_NUM_NC; c.pin_reset = GPIO_NUM_NC;     // Freenove ESP32-S3 CAM: neither is wired
        c.xclk_freq_hz = 20000000;
        c.pixel_format = PIXFORMAT_JPEG;
        c.frame_size = FRAMESIZE_UXGA;                           // 1600 x 1200: pixels left after the A5 crop
        c.jpeg_quality = 6;                                      // 0..63, lower = better (was 12; 2026-12-24 full-page view)
        c.fb_count = 1;
        c.fb_location = CAMERA_FB_IN_PSRAM;
        c.grab_mode = CAMERA_GRAB_LATEST;
        esp_err_t err = esp_camera_init(&c);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "camera init failed: 0x%x", err);
            MitraDiag::Get().Note("camera init failed 0x%x", err);
            return false;
        }
        if (sensor_t* s = esp_camera_sensor_get()) {
            s->set_hmirror(s, hmirror_ ? 1 : 0);
            s->set_vflip(s, vflip_ ? 1 : 0);
        }
        // the first frames after start are dark / green: auto exposure and white balance need a few (ASSUMED 6)
        bool ok = false;
        for (int i = 0; i < SETTLE_FRAMES + 1; i++) {
            camera_fb_t* fb = esp_camera_fb_get();
            if (!fb) continue;
            if (i == SETTLE_FRAMES && fb->format == PIXFORMAT_JPEG && fb->len > 0) {
                jpeg_ = (uint8_t*)heap_caps_malloc(fb->len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (jpeg_) {
                    memcpy(jpeg_, fb->buf, fb->len);
                    len_ = fb->len;
                    w_ = fb->width;
                    h_ = fb->height;
                    ok = true;
                }
            }
            esp_camera_fb_return(fb);
        }
        esp_camera_deinit();                                    // frees the driver's internal RAM again
        ESP_LOGI(TAG, "photo %ux%u, %u bytes, %d ms (camera on and off again); internal heap free %u", w_, h_,
                 (unsigned)len_, (int)((esp_timer_get_time() - t0) / 1000),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        return ok;
    }

    std::expected<std::string, std::string> Explain(const std::string& question) override {
        return Explain(question, url_, token_);
    }

    std::expected<std::string, std::string> Explain(const std::string& question, const std::string& url,
                                                    const std::string& token) override {
        if (url.empty()) return std::unexpected("no photo address from the server");
        if (!jpeg_) return std::unexpected("no photo taken");
        const std::string boundary = "----MITRA_CAMERA_BOUNDARY";
        std::string head = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"question\"\r\n\r\n" + question +
                           "\r\n--" + boundary +
                           "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"camera.jpg\"\r\n"
                           "Content-Type: image/jpeg\r\n\r\n";
        const std::string tail = "\r\n--" + boundary + "--\r\n";
        auto http = Board::GetInstance().GetNetwork()->CreateHttp(3);
        http->SetHeader("Device-Id", SystemInfo::GetMacAddress().c_str());
        http->SetHeader("Client-Id", Board::GetInstance().GetUuid().c_str());
        if (!token.empty()) http->SetHeader("Authorization", "Bearer " + token);
        http->SetHeader("Content-Type", "multipart/form-data; boundary=" + boundary);
        http->SetHeader("Content-Length", std::to_string(head.size() + len_ + tail.size()));
        if (auto opened = http->Open("POST", url); !opened) {
            ESP_LOGE(TAG, "upload: cannot open %s", url.c_str());
            http->Close();
            return std::unexpected("cannot reach the server for the photo");
        }
        // in 4 KB parts: one 60 KB write ran into "Send failed: errno 11" (2026-12-25)
        auto write_all = [&http](const uint8_t* p, size_t n) -> bool {
            while (n > 0) {
                auto w = http->Write((const char*)p, std::min<size_t>(n, 4096));
                if (!w || *w <= 0 || (size_t)*w > n) return false;
                p += *w;
                n -= (size_t)*w;
            }
            return true;
        };
        bool sent = write_all((const uint8_t*)head.data(), head.size()) && write_all(jpeg_, len_) &&
                    write_all((const uint8_t*)tail.data(), tail.size());
        if (!sent) {
            ESP_LOGE(TAG, "upload failed (internal heap free %u)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            MitraDiag::Get().Note("photo upload failed, internal heap %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            http->Close();
            return std::unexpected("photo upload failed");
        }
        auto code = http->GetStatusCode();
        if (!code || *code != 200) {
            http->Close();
            return std::unexpected("the server did not take the photo");
        }
        std::string r = http->ReadAll();
        http->Close();
        ESP_LOGI(TAG, "uploaded %u bytes: %s", (unsigned)len_, r.substr(0, 100).c_str());
        return r;
    }

private:
    static constexpr const char* TAG = "MitraCamera";
    static constexpr int SETTLE_FRAMES = 6;
    std::string url_, token_;
    bool hmirror_ = false, vflip_ = false;
    uint8_t* jpeg_ = nullptr;
    size_t len_ = 0;
    unsigned w_ = 0, h_ = 0;
};
