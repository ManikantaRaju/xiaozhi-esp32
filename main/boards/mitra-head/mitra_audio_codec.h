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
        for (int i = 0; i < frames; i++) {
            dest[2 * i] = i < got ? mic_[i] : 0;
            dest[2 * i + 1] = read_ < write_ ? ref_[read_++] : 0;     // what the speaker played (silence if nothing)
        }
        if (read_ == write_) read_ = write_ = 0;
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
    std::vector<int16_t> ref_, mic_;
    std::vector<int32_t> raw_;
    float hp_a_ = 0, hp_x1_ = 0, hp_y1_ = 0, hp_x2_ = 0, hp_y2_ = 0;
    size_t read_ = 0, write_ = 0;
    std::mutex mutex_;
};
