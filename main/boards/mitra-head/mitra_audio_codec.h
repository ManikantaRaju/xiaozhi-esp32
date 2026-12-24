// Mitra head audio: INMP441 + MAX98357A on one duplex I2S bus (no codec chip), with an optional SOFTWARE echo
// reference: there is no hardware loop-back, so every block sent to the speaker is kept and handed to the AEC as
// the second input channel (same idea as boards/espressif/esp32-s3-box-lite/box_audio_codec_lite.cc). Mic and
// speaker share the I2S clock, so the reference and the mic stay in step; the AEC absorbs the fixed DMA delay.
#pragma once

#include "codecs/no_audio_codec.h"
#include "config.h"
#include <driver/i2s_std.h>
#include <vector>
#include <mutex>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include "mitra_voice_level.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

class MitraAudioCodec : public NoAudioCodecDuplex {
public:
    MitraAudioCodec(int input_rate, int output_rate, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout,
                    gpio_num_t din, bool soft_reference)
        : NoAudioCodecDuplex(input_rate, output_rate, bclk, ws, dout, din) {
        input_reference_ = soft_reference;
        input_channels_ = soft_reference ? 2 : 1;          // mic (+ reference)
        if (soft_reference) ref_.resize(8192);
        float rc = 1.0f / (2.0f * 3.14159265f * MITRA_MIC_HP_HZ), dt = 1.0f / input_rate;
        hp_a_ = rc / (rc + dt);
    }

    // Full volume at every start (user 2026-12-09: "highest"). Xiaozhi scales the samples by (volume / 100)^2, so its
    // default 70 played at half amplitude. "Hey Kira, turn the volume down" still works until the next restart.
    void Start() override {
        NoAudioCodecDuplex::Start();
        if (output_volume_ != 100) SetOutputVolume(100);
    }

protected:
    // Mic path = the one that recognised far better in the user's ESP32-Groq-Speech-to-Text test sketch (same INMP441,
    // same pins, 2026-11-28): two cascaded one-pole high-pass filters at MITRA_MIC_HP_HZ remove the DC offset and the
    // 20-120 Hz rumble (14-22 dB above the speech bands on this mic - it used up the headroom), THEN gain MITRA_MIC_GAIN
    // on the 16-bit sample. History: the stock no-codec read (x16, no filter) clipped every utterance; x4 without the
    // filter still left the rumble in.
    int MicRead(int16_t* dest, int samples) {
        size_t bytes_read = 0;
        raw_.resize(samples);
        if (i2s_channel_read(rx_handle_, raw_.data(), samples * sizeof(int32_t), &bytes_read, 200) != ESP_OK) return 0;
        int n = bytes_read / sizeof(int32_t);
        for (int i = 0; i < n; i++) {
            float x = (float)(raw_[i] >> 8) * (1.0f / 256.0f);         // 24-bit sample, scaled like a 16-bit one
            float a1 = hp_a_ * (hp_y1_ + x - hp_x1_); hp_x1_ = x;  hp_y1_ = a1;   // stage 1
            float b1 = hp_a_ * (hp_y2_ + a1 - hp_x2_); hp_x2_ = a1; hp_y2_ = b1;  // stage 2
            int32_t v = (int32_t)(b1 * MITRA_MIC_GAIN);
            dest[i] = v > INT16_MAX ? INT16_MAX : v < -INT16_MAX ? -INT16_MAX : (int16_t)v;
        }
        return n;
    }

    int Read(int16_t* dest, int samples) override {
        if (!input_reference_) return MicRead(dest, samples);
        int frames = samples / 2;
        mic_.resize(frames);
        int got = MicRead(mic_.data(), frames);
        std::lock_guard<std::mutex> lock(mutex_);
        float ref_sq = 0;
        for (int i = 0; i < frames; i++) {
            dest[2 * i] = i < got ? mic_[i] : 0;
            dest[2 * i + 1] = read_ < write_ ? ref_[read_++] : 0;     // what the speaker played (silence if nothing)
            ref_sq += (float)dest[2 * i + 1] * dest[2 * i + 1];
            if (cap_n_ < kCapLen) {                                     // echo-delay measurement (see Measure)
                cap_mic_[cap_n_] = dest[2 * i];
                cap_ref_[cap_n_] = dest[2 * i + 1];
                if (++cap_n_ == kCapLen && measure_task_) xTaskNotifyGive(measure_task_);
            }
        }
        if (read_ == write_) read_ = write_ = 0;
        if (frames > 0) {
            // Kira's loudness for the eyes (mitra_voice_level.h): -45 dBFS -> 0 .. -12 dBFS -> 1
            float db = 10 * log10f(ref_sq / frames + 1e-3f) - 90.3f;
            g_mitra_voice_level.store(std::fmax(0.f, std::fmin(1.f, (db + 45.f) / 33.f)), std::memory_order_relaxed);
            g_mitra_voice_level_us.store(esp_timer_get_time(), std::memory_order_relaxed);
        }
        return samples;
    }

    int Write(const int16_t* data, int samples) override {
        int n = NoAudioCodecDuplex::Write(data, samples);
        if (input_reference_ && output_enabled_) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (read_ == write_) {
                // playback (re)starts: the samples written now reach the speaker only after the I2S DMA queue
                // (6 x 240 samples = 90 ms) - without this delay the AEC got its reference ~90 ms before the echo and
                // Mitra heard itself ("Hello" -> ASR "Hello.", 2026-11-28; stage 6 measured 107 ms speaker -> mic)
                read_ = write_ = 0;
                size_t d = (size_t)MITRA_AEC_REF_DELAY_MS * output_sample_rate_ / 1000;
                std::fill(ref_.begin(), ref_.begin() + d, 0);
                write_ = d;
                if (measures_left_ > 0 && cap_n_ >= kCapLen && !measuring_) { measures_left_--; cap_n_ = 0; }  // start a capture
            }
            if ((size_t)samples > ref_.size() / 2) { data += samples - ref_.size() / 2; samples = ref_.size() / 2; }
            if (write_ - read_ + samples > ref_.size()) read_ = write_ + samples - ref_.size();   // keep the newest
            if (read_) {
                memmove(ref_.data(), ref_.data() + read_, (write_ - read_) * sizeof(int16_t));
                write_ -= read_;
                read_ = 0;
            }
            memcpy(&ref_[write_], data, samples * sizeof(int16_t));
            write_ += samples;
        }
        return n;
    }

private:
    // ---- echo-delay measurement (2026-12-23). MITRA_AEC_REF_DELAY_MS was ASSUMED (80 ms) and Kira's voice got past the
    // AEC at full level. At the start of the first kMeasures playbacks after boot, 2 s of the raw mic (before the AEC)
    // and of the reference handed to the AEC are kept; a low-priority task finds the lag where they match best and logs
    //   MitraAEC: echo arrives +X ms after the reference (corr c) -> set MITRA_AEC_REF_DELAY_MS to about Y
    // X > 0: the reference is early (raise the delay); X < 0: late. The AEC tolerates a few ms either way.
    static constexpr int kCapLen = AUDIO_INPUT_SAMPLE_RATE * 2;
    static constexpr int kMeasures = 8;
    int16_t* cap_mic_ = nullptr;
    int16_t* cap_ref_ = nullptr;
    int cap_n_ = kCapLen;                    // == kCapLen: not capturing (only touched under mutex_)
    int measures_left_ = 0;
    volatile bool measuring_ = false;
    TaskHandle_t measure_task_ = nullptr;

public:
    void StartEchoMeasure() {
        if (!input_reference_ || measure_task_) return;
        cap_mic_ = (int16_t*)heap_caps_malloc(kCapLen * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        cap_ref_ = (int16_t*)heap_caps_malloc(kCapLen * sizeof(int16_t), MALLOC_CAP_SPIRAM);
        if (!cap_mic_ || !cap_ref_) return;
        measures_left_ = kMeasures;
        xTaskCreatePinnedToCore([](void* p) { ((MitraAudioCodec*)p)->MeasureLoop(); }, "mitra_aec", 4096, this, 1,
                                &measure_task_, 1);
    }

private:
    void MeasureLoop() {
        static constexpr int D = 4;                              // 16 kHz -> 4 kHz (1 lag step = 0.25 ms)
        static constexpr int N = kCapLen / D;
        static constexpr int LMIN = -200 * 4, LMAX = 250 * 4;    // lags tried: -200 .. +250 ms
        float* m = (float*)heap_caps_malloc(N * sizeof(float), MALLOC_CAP_SPIRAM);
        float* r = (float*)heap_caps_malloc(N * sizeof(float), MALLOC_CAP_SPIRAM);
        if (!m || !r) { vTaskDelete(nullptr); return; }
        for (bool last = false; !last;) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            measuring_ = true;
            float er = 0, em = 0;
            for (int i = 0; i < N; i++) {
                float a = 0, b = 0;
                for (int k = 0; k < D; k++) { a += cap_mic_[i * D + k]; b += cap_ref_[i * D + k]; }
                m[i] = a / D; r[i] = b / D; em += m[i] * m[i]; er += r[i] * r[i];
            }
            float ref_db = 10 * log10f(er / N + 1e-3f) - 90.3f, mic_db = 10 * log10f(em / N + 1e-3f) - 90.3f;
            if (ref_db < -45) {
                ESP_LOGI("MitraAEC", "measure skipped: reference too quiet (%.0f dBFS)", ref_db);
                measuring_ = false;
                std::lock_guard<std::mutex> l(mutex_);
                last = measures_left_ == 0;
                continue;
            }
            int best = 0; float bc = -2, second = -2; int best2 = 0;
            for (int L = LMIN; L <= LMAX; L++) {                  // corr(mic[i + L], ref[i])
                float s = 0, mm = 0, rr = 0;
                int i0 = L < 0 ? -L : 0, i1 = L > 0 ? N - L : N;
                for (int i = i0; i < i1; i++) { float a = m[i + L], b = r[i]; s += a * b; mm += a * a; rr += b * b; }
                float c = (mm > 0 && rr > 0) ? s / sqrtf(mm * rr) : 0;
                if (c > bc) { if (abs(L - best) > 8) { second = bc; best2 = best; } bc = c; best = L; }
                else if (c > second && abs(L - best) > 8) { second = c; best2 = L; }
                if ((L & 63) == 0) vTaskDelay(1);                   // stay out of everyone's way
            }
            float lag_ms = best / 4.0f;
            ESP_LOGI("MitraAEC", "echo arrives %+.1f ms after the reference (corr %.2f, next peak %.2f at %+.1f ms; "
                     "mic %.0f dBFS, ref %.0f dBFS) -> set MITRA_AEC_REF_DELAY_MS to about %.0f",
                     lag_ms, bc, second, best2 / 4.0f, mic_db, ref_db, MITRA_AEC_REF_DELAY_MS + lag_ms);
            measuring_ = false;
            std::lock_guard<std::mutex> l(mutex_);
            last = measures_left_ == 0;
        }
        // all kMeasures done (2026-12-24): no capture can start again, so the buffers and this task's 4 KB internal
        // stack go back (measure_task_ stays set: StartEchoMeasure never restarts it, nothing notifies it any more)
        {
            std::lock_guard<std::mutex> l(mutex_);
            heap_caps_free(cap_mic_);
            heap_caps_free(cap_ref_);
            cap_mic_ = cap_ref_ = nullptr;
        }
        heap_caps_free(m);
        heap_caps_free(r);
        ESP_LOGI("MitraAEC", "echo measurements done, task ended");
        vTaskDelete(nullptr);
    }

    std::vector<int16_t> ref_, mic_;
    std::vector<int32_t> raw_;
    float hp_a_ = 0, hp_x1_ = 0, hp_y1_ = 0, hp_x2_ = 0, hp_y2_ = 0;
    size_t read_ = 0, write_ = 0;
    std::mutex mutex_;
};
