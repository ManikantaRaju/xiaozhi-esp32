// Mitra head: animated eyes that follow what Mitra is doing (the stage 8 sketch's eyes, head/mitra_head_s8/eyes.h,
// moved into Xiaozhi). A full-screen canvas on LVGL's top layer over the stock chat UI, redrawn up to 20 times a
// second (a frame equal to the last one is skipped) from an LVGL timer (runs in the LVGL task, display lock held).
//
// What drives them, every frame:
// - Xiaozhi's device state: idle = calm, looking around, blinking (sleepy after 3 min); connecting = thinking (looking
//   up); listening = wide open, looking at the child; speaking = a gentle talking bob + the emotion the AI sends
//   (SetEmotion: happy, sad, surprised, thinking, angry, loving, winking, sleepy, confused, ...).
// - The motion board (MitraMotion): while it draws, the eyes look at the pen (live position from STATUS, robot mm),
//   lids a little lower (concentrating). When a drawing ends: happy (done), surprised (stopped), oops (failed).
// - Subtitles (2026-12-09): the bottom TEXT_H rows show what Mitra heard (yellow) and what it says (white), 2 lines,
//   long ones scroll; cleared when a new turn starts and 8 s after Mitra is idle again. The eyes sit higher to make room.
// - Text the child or parent must read (Wi-Fi setup, activation code, upgrade, errors, system messages) hides the
//   eyes so the stock UI shows; a system message shows for 4 s.
#pragma once

#include <esp_heap_caps.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include "application.h"
#include "display/lcd_display.h"
#include "settings.h"
#include "mitra_motion.h"
#include "mitra_voice_level.h"
#include "mitra_cpu.h"
#include "mitra_diag.h"

class MitraEyesDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void SetupUI() override {
        SpiLcdDisplay::SetupUI();
        DisplayLockGuard lock(this);
        buf_ = (uint16_t*)heap_caps_aligned_alloc(64, W * H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf_) buf_ = (uint16_t*)heap_caps_aligned_alloc(64, W * H * 2, MALLOC_CAP_8BIT);
        if (!buf_) { ESP_LOGE("MitraEyes", "no memory for the eyes: stock UI only"); return; }
        if (lv_draw_buf_width_to_stride(W, LV_COLOR_FORMAT_RGB565) != W * 2) {   // the drawing code assumes no padding
            ESP_LOGE("MitraEyes", "canvas stride is padded: stock UI only");
            return;
        }
        memset(buf_, 0, W * H * 2);
        bright_ = std::clamp((int)Settings("mitra").GetInt("eye_bright", 100), MIN_BRIGHT, 100);
        canvas_ = lv_canvas_create(lv_layer_top());
        lv_canvas_set_buffer(canvas_, buf_, W, H, LV_COLOR_FORMAT_RGB565);
        lv_obj_set_pos(canvas_, (width_ - W) / 2, (height_ - H) / 2);
        lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_CLICKABLE);
        label_ = lv_label_create(lv_layer_top());
        lv_obj_set_size(label_, W - 4, TEXT_H);
        lv_obj_set_pos(label_, (width_ - W) / 2 + 2, (height_ - H) / 2 + H - TEXT_H);
        lv_obj_set_style_text_font(label_, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_align(label_, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_bg_color(label_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(label_, LV_OPA_COVER, 0);
        lv_label_set_long_mode(label_, LV_LABEL_LONG_MODE_SCROLL);
        lv_label_set_text(label_, "");
        lv_obj_add_flag(label_, LV_OBJ_FLAG_HIDDEN);
        next_blink_ = Now() + 2.0f;
        next_glance_ = Now() + 1.5f;
        lv_timer_create([](lv_timer_t* t) { static_cast<MitraEyesDisplay*>(lv_timer_get_user_data(t))->Frame(); },
                        50, this);
    }

    bool SetEmotion(const char* emotion) override {
        {
            std::lock_guard<std::mutex> l(mu_);
            emotion_ = emotion ? emotion : "neutral";
            emotion_at_ = Now();
        }
        return SpiLcdDisplay::SetEmotion(emotion);
    }

    void SetChatMessage(const char* role, const char* content) override {
        if (role && !strcmp(role, "system") && content && content[0]) {
            std::lock_guard<std::mutex> l(mu_);
            text_until_ = Now() + 4.0f;                   // let the stock UI show it
        } else if (role && (!strcmp(role, "user") || !strcmp(role, "assistant")) && content && content[0]) {
            bool user = !strcmp(role, "user");
            // the child said just "stop" while a drawing runs: stop now, not after the LLM (it may also call stop)
            if (user && MitraMotion::IsStopCommand(content) && MitraMotion::Get().Busy()) {
                ESP_LOGI("MitraEyes", "heard stop: stopping the drawing");
                MitraMotion::Get().Stop();
            }
            std::lock_guard<std::mutex> l(mu_);           // shown by Frame() (LVGL calls only with the display lock)
            sub_text_ = content;
            sub_user_ = user;
            sub_at_ = Now();
            sub_dirty_ = true;
            if (user) {
                think_until_ = Now() + 10.0f;              // words heard: think until Mitra's first sentence
            } else if (think_until_ > 0 || voice_end_ > 0) {  // Mitra's first sentence: done thinking; timing for Gate A
                if (voice_end_ > 0)
                    ESP_LOGI("MitraTiming", "reply %.0f ms (voice end -> first sentence), thinking face %.0f ms after voice end",
                             (Now() - voice_end_) * 1000, think_shown_ > 0 ? (think_shown_ - voice_end_) * 1000 : -1.0f);
                think_until_ = 0;
                voice_end_ = think_shown_ = 0;
            }
        }
        SpiLcdDisplay::SetChatMessage(role, content);
    }

    // Brightness of what the eyes draw, 10..100 % (saved). The backlight itself stays full (wired to 3V3, config.h):
    // black stays the panel's black, the eyes and subtitles get darker.
    int Brightness() const { return bright_; }
    void SetBrightness(int pct) {
        bright_ = std::clamp(pct, MIN_BRIGHT, 100);
        Settings("mitra", true).SetInt("eye_bright", bright_);
        std::lock_guard<std::mutex> l(mu_);
        sub_dirty_ = true;                          // subtitle colour follows
    }

private:
    static constexpr int MIN_BRIGHT = 10;
    std::atomic<int> bright_{100};

    // RGB565 colour at the current brightness
    uint16_t Dim(uint16_t c) const {
        int b = bright_;
        if (b >= 100 || c == 0) return c;
        int r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, bl = c & 0x1F;
        r = (r * b + 50) / 100; g = (g * b + 50) / 100; bl = (bl * b + 50) / 100;
        return (uint16_t)((r << 11) | (g << 5) | bl);
    }
    lv_color_t DimLv(uint32_t rgb) const {
        int b = bright_;
        return lv_color_make(((rgb >> 16) & 0xFF) * b / 100, ((rgb >> 8) & 0xFF) * b / 100, (rgb & 0xFF) * b / 100);
    }

    static constexpr int W = 160, H = 128;
    static constexpr int EYE_W = 40, EYE_H = 56, CX_L = 50, CX_R = 110, CY = 46;   // CX_L = the child's left
    static constexpr int TEXT_H = 32;               // subtitle band at the bottom (2 lines of Montserrat 14)
    static constexpr uint16_t WHITE = 0xFFFF, BLACK = 0x0000, PINK = 0xFBD2, CYAN = 0x07FF;

    // one eye's shape; every frame the drawn shape eases toward the target
    struct Eye {
        float w = EYE_W, h = EYE_H, dx = 0, dy = 0;
        float lid_in = 0, lid_out = 0;  // top lid cover (0..1 of the eye height) at the inner / outer corner
        float happy = 0;                // > 0.5: bottom cut away (smiling eye)
        float open = 1;                 // blink / wink
    };
    struct Face { Eye l, r; float cheeks = 0, bob = 0, shake = 0, sweat = 0; };

    lv_obj_t* canvas_ = nullptr;
    lv_obj_t* label_ = nullptr;
    std::string sub_text_;
    bool sub_user_ = false, sub_dirty_ = false, sub_shown_ = false;
    float sub_at_ = 0;
    uint16_t* buf_ = nullptr;
    bool dry_ = false;                                      // Rect() only adds to sig_ (Frame: skip unchanged frames)
    uint32_t sig_ = 0, drawn_sig_ = 0;
    std::mutex mu_;
    std::string emotion_ = "neutral";
    float emotion_at_ = 0, text_until_ = 0, think_until_ = 0;
    // the head's own voice detector (AFE VAD, 100 ms of silence = end): the thinking face starts at the end of the
    // child's speech instead of ~1 s later when the server's text arrives (Gate A: eyes react <= 0.2 s)
    bool voice_ = false;
    float voice_start_ = 0, voice_end_ = 0, think_shown_ = 0, next_heap_ = 0;
    MitraCpu cpu_;
    unsigned low_noted_ = 1u << 30;
    Face cur_;
    float next_blink_ = 0, blink_t_ = -1, next_glance_ = 0, gx_ = 0, gy_ = 0;
    float voice_lvl_ = 0;     // Kira's voice level, smoothed (fast up, slower down) - the talking bob follows it
    float idle_since_ = 0, reaction_until_ = 0;
    int last_state_ = -1;
    uint32_t seen_jobs_ = 0;
    MitraMotion::End reaction_ = MitraMotion::End::None;
    bool hidden_ = false;

    static float Now() { return esp_timer_get_time() / 1e6f; }
    static float Rand(float a, float b) { return a + (b - a) * (esp_random() % 10000) / 10000.0f; }
    static float Ease(float c, float t, float k) { return c + (t - c) * k; }

    // ---------------- what the face should be now ----------------
    void Expression(const std::string& e, Face& f) {
        auto both = [&](auto fn) { fn(f.l); fn(f.r); };
        if (e == "happy" || e == "laughing" || e == "funny" || e == "relaxed" || e == "delicious" || e == "confident" ||
            e == "cool") {
            both([](Eye& y) { y.happy = 1; y.h = EYE_H * 0.9f; });
            if (e == "laughing" || e == "funny") f.bob = 1.5f;
        } else if (e == "loving" || e == "kissy") {
            both([](Eye& y) { y.happy = 1; y.h = EYE_H * 0.9f; });
            f.cheeks = 1;
        } else if (e == "sad" || e == "crying") {
            both([](Eye& y) { y.lid_out = 0.45f; y.lid_in = 0.1f; y.dy = 6; y.h = EYE_H * 0.9f; });
            if (e == "crying") f.sweat = 1;
        } else if (e == "angry") {
            both([](Eye& y) { y.lid_in = 0.45f; y.lid_out = 0.1f; y.h = EYE_H * 0.9f; });
        } else if (e == "surprised" || e == "shocked") {
            both([](Eye& y) { y.w = EYE_W * 1.15f; y.h = EYE_H * 1.12f; y.dy = -3; });
        } else if (e == "thinking") {
            both([](Eye& y) { y.dx = 10; y.dy = -10; y.lid_in = y.lid_out = 0.15f; y.h = EYE_H * 0.9f; });
        } else if (e == "confused") {
            f.l.h = EYE_H * 0.75f; f.l.lid_in = f.l.lid_out = 0.2f;
            f.r.w = EYE_W * 1.08f; f.r.h = EYE_H * 1.05f;
        } else if (e == "winking") {
            f.r.happy = 1; f.r.open = 0.35f; f.l.happy = 1;
        } else if (e == "embarrassed") {
            both([](Eye& y) { y.dx = -8; y.dy = 8; y.happy = 1; });
            f.cheeks = 1;
        } else if (e == "sleepy") {
            both([](Eye& y) { y.lid_in = y.lid_out = 0.55f; y.dy = 4; });
        } else if (e == "silly") {
            f.l.w = EYE_W * 0.8f; f.l.h = EYE_H * 0.8f; f.r.w = EYE_W * 1.15f; f.r.h = EYE_H * 1.12f;
        }
        // neutral and anything unknown (incl. Xiaozhi's alert icons): the plain face
    }

    void Target(Face& f, float now, int state) {
        auto& m = MitraMotion::Get();
        auto both = [&](auto fn) { fn(f.l); fn(f.r); };

        // a drawing just ended: react for 2.5 s
        MitraMotion::End how;
        uint32_t jobs = m.Finished(&how);
        if (jobs != seen_jobs_) {
            if (seen_jobs_ != 0 || jobs > 0) { reaction_ = how; reaction_until_ = now + 2.5f; }
            seen_jobs_ = jobs;
        }
        std::string emo;
        float emo_age, think_until, voice_end;
        {
            std::lock_guard<std::mutex> l(mu_);
            emo = emotion_;
            emo_age = now - emotion_at_;
            think_until = think_until_;
            voice_end = voice_end_;
        }

        // thinking: the child stopped talking (head VAD) or its words arrived, until Mitra's first sentence. In the
        // speaking state too: the server sends "tts start" right with the words, before the LLM has answered.
        bool thinking = (state == kDeviceStateListening || state == kDeviceStateSpeaking) &&
                        (now < think_until || (voice_end > 0 && now - voice_end < 10));
        if (thinking && !m.Busy() && now >= reaction_until_) {
            if (voice_end > 0) {
                std::lock_guard<std::mutex> l(mu_);
                if (think_shown_ == 0) think_shown_ = now;
            }
            Expression("thinking", f);
            return;
        }

        if (now < reaction_until_) {
            if (reaction_ == MitraMotion::End::Done) {
                Expression("happy", f);
                f.bob = 1.2f;
            } else if (reaction_ == MitraMotion::End::Failed) {
                float t = 2.5f - (reaction_until_ - now);
                both([](Eye& y) { y.w = EYE_W * 1.1f; y.h = EYE_H * 1.12f; });
                f.shake = t < 0.6f ? sinf(t * 40) * 6 * (0.6f - t) / 0.6f : 0;
                f.sweat = 1;
            } else {
                Expression("surprised", f);
            }
            return;
        }

        if (m.Busy()) {                                    // drawing: watch the pen
            MitraMotion::Pen p = m.GetPen();
            if (p.valid) {
                // robot x + = the robot's right = the child's left = screen left; near the robot (zone near edge) = look down
                float gx = -std::fmax(-1.f, std::fmin(1.f, p.x / 105.f)) * 14;
                float gy = 14 - std::fmax(0.f, std::fmin(1.f, (p.y - MitraMotion::ZY0) / (MitraMotion::ZY1 - MitraMotion::ZY0))) * 12;
                both([&](Eye& y) { y.dx = gx; y.dy = gy; });
            } else {
                both([](Eye& y) { y.dy = 10; });
            }
            both([](Eye& y) { y.lid_in = y.lid_out = 0.25f; y.h = EYE_H * 0.85f; });
            if (state == kDeviceStateSpeaking) f.bob = 0.6f;
            return;
        }

        switch (state) {
            case kDeviceStateListening:
                both([](Eye& y) { y.w = EYE_W * 1.05f; y.h = EYE_H * 1.07f; y.dy = -2; });
                break;
            case kDeviceStateSpeaking:
                Expression(emo, f);
                f.bob = std::fmax(f.bob, 0.8f);
                break;
            case kDeviceStateConnecting:
                Expression("thinking", f);
                break;
            default: {                                     // idle / starting: calm, looks around, sleepy after 3 min
                if (state == kDeviceStateIdle && emo_age < 4 && emo != "neutral") Expression(emo, f);
                if (now > next_glance_) {
                    bool centre = Rand(0, 1) < 0.4f;
                    gx_ = centre ? 0 : Rand(-10, 10);
                    gy_ = centre ? 0 : Rand(-5, 6);
                    next_glance_ = now + Rand(1.5f, 4.0f);
                }
                both([&](Eye& y) { y.dx += gx_; y.dy += gy_; });
                if (state == kDeviceStateIdle && now - idle_since_ > 180) Expression("sleepy", f);
                break;
            }
        }
    }

    // ---------------- one frame ----------------
    void Frame() {
        if (!canvas_) return;
        float now = Now();
        int state = Application::GetInstance().GetDeviceState();
        if (state != last_state_) {
            std::lock_guard<std::mutex> l(mu_);
            if (state == kDeviceStateListening) {          // a new turn: clear the last one's subtitle
                if (!sub_text_.empty() && now - sub_at_ > 0.5f) { sub_text_.clear(); sub_dirty_ = true; }
            }
            if (state != kDeviceStateListening && state != kDeviceStateSpeaking) {   // idle etc.: done thinking
                think_until_ = 0;
                voice_end_ = think_shown_ = 0;
            }
            last_state_ = state;
            idle_since_ = now;
        }
        float text_until;
        { std::lock_guard<std::mutex> l(mu_); text_until = text_until_; }
        bool hide = state == kDeviceStateWifiConfiguring || state == kDeviceStateActivating ||
                    state == kDeviceStateUpgrading || state == kDeviceStateFatalError ||
                    state == kDeviceStateAudioTesting || now < text_until;
        if (hide != hidden_) {
            hidden_ = hide;
            if (hide) lv_obj_add_flag(canvas_, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_HIDDEN);
            sub_dirty_ = true;
        }
        Voice(now, state);
        Subtitle(now, state, hide);
        if (hide) return;

        Face t;
        Target(t, now, state);
        // ease toward the target (~0.25 per frame at 20 fps: a smooth glance in ~0.2 s)
        auto ease = [](Eye& c, const Eye& g) {
            const float k = 0.25f;
            c.w = Ease(c.w, g.w, k); c.h = Ease(c.h, g.h, k); c.dx = Ease(c.dx, g.dx, k); c.dy = Ease(c.dy, g.dy, k);
            c.lid_in = Ease(c.lid_in, g.lid_in, k); c.lid_out = Ease(c.lid_out, g.lid_out, k);
            c.happy = Ease(c.happy, g.happy, 0.35f); c.open = Ease(c.open, g.open, 0.35f);
        };
        ease(cur_.l, t.l);
        ease(cur_.r, t.r);
        cur_.cheeks = Ease(cur_.cheeks, t.cheeks, 0.2f);
        cur_.bob = t.bob;
        cur_.shake = t.shake;
        cur_.sweat = t.sweat;

        // blink every 2-5 s (not while smiling: the eye is already an arc)
        float blink = 1;
        if (blink_t_ < 0 && now > next_blink_ && cur_.l.happy < 0.5f) blink_t_ = now;
        if (blink_t_ >= 0) {
            float b = (now - blink_t_) / 0.25f;            // 0.25 s: close + open
            if (b >= 1) { blink_t_ = -1; next_blink_ = now + Rand(2.0f, 5.0f); }
            else blink = std::fabs(1 - 2 * b) * 0.95f + 0.05f;
        }

        // talking: the eyes bob and open a little with Kira's real voice level (mitra_voice_level.h, 2026-12-25):
        // still in the pauses, bigger on loud words. Without a fresh level (no AEC reference) the old fixed rhythm.
        bool fresh = esp_timer_get_time() - g_mitra_voice_level_us.load(std::memory_order_relaxed) < 300000;
        float raw = fresh ? g_mitra_voice_level.load(std::memory_order_relaxed) : 0.f;
        voice_lvl_ = raw > voice_lvl_ ? voice_lvl_ + (raw - voice_lvl_) * 0.7f : voice_lvl_ * 0.6f;
        float bob = 0;
        Eye el = cur_.l, er = cur_.r;
        if (state == kDeviceStateSpeaking && fresh && cur_.bob > 0) {
            bob = -voice_lvl_ * 5 * cur_.bob;
            el.h *= 1 + 0.10f * voice_lvl_;
            er.h *= 1 + 0.10f * voice_lvl_;
        } else if (cur_.bob > 0) {
            bob = -std::fabs(sinf(now * 7)) * 3 * cur_.bob;
        }
        auto draw = [&] {
            DrawEye(CX_L, CY + bob, el, blink, true);
            DrawEye(CX_R, CY + bob, er, blink, false);
            if (cur_.cheeks > 0.3f) {
                RoundRect(CX_L - 12 + (int)cur_.l.dx, CY + 26 + (int)cur_.l.dy, 24, 6, 3, PINK);
                RoundRect(CX_R - 12 + (int)cur_.r.dx, CY + 26 + (int)cur_.r.dy, 24, 6, 3, PINK);
            }
            if (cur_.sweat > 0.5f) {
                int y = CY - 26 + (int)fmodf(now * 14, 30);
                Circle(CX_R + 30, y, 4, CYAN);
                for (int k = 1; k <= 8; k++) Rect(CX_R + 30 - (8 - k) / 2, y - 4 - k, 8 - k + 1, 1, CYAN);   // drop tip
            }
        };
        // a frame that would come out the same as the last one is not drawn or sent (2026-12-24: the eyes took 50-60 %
        // of core 1 redrawing an unchanged face 20 times a second; MitraCpu log): first only the shapes' signature
        dry_ = true;
        sig_ = 2166136261u;
        draw();
        dry_ = false;
        if (sig_ == drawn_sig_) return;
        drawn_sig_ = sig_;
        memset(buf_, 0, W * H * 2);
        draw();
        lv_obj_invalidate(canvas_);
    }

    // the head's voice detector while listening: speech start / end (end = the moment the thinking face starts)
    void Voice(float now, int state) {
        bool v = Application::GetInstance().GetAudioService().IsVoiceDetected();
        std::unique_lock<std::mutex> l(mu_);               // voice_end_ / think_shown_ are also set by SetChatMessage
        if (state != kDeviceStateListening) {
            voice_ = false;
        } else if (v && !voice_) {
            voice_ = true;
            voice_start_ = now;
            voice_end_ = think_shown_ = 0;                  // talking (again): listening eyes
        } else if (!v && voice_) {
            voice_ = false;
            if (now - voice_start_ >= 0.3f) voice_end_ = now;   // not a click or a cough
        }
        l.unlock();
        if (now >= next_heap_) {                            // Gate A soak: heap must stay flat over 30 min
            next_heap_ = now + 60;
            ESP_LOGI("MitraHeap", "internal %u (min %u), psram %u (min %u)",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
            cpu_.Log();                                     // load per core over the same minute (mitra_cpu.h)
            unsigned low = (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
            if (low < low_noted_ && low < 20000) {         // a new low of the internal heap: into the report
                low_noted_ = low;
                MitraDiag::Get().Note("internal heap low point %u B", low);
            }
        }
    }

    void Subtitle(float now, int state, bool hide) {
        std::lock_guard<std::mutex> l(mu_);
        if (!sub_text_.empty() && state == kDeviceStateIdle && now - idle_since_ > 8 && now - sub_at_ > 8) {
            sub_text_.clear();
            sub_dirty_ = true;
        }
        if (!sub_dirty_) return;
        sub_dirty_ = false;
        bool show = !hide && !sub_text_.empty();
        if (show) {
            lv_obj_set_style_text_color(label_, DimLv(sub_user_ ? 0xFFD54A : 0xFFFFFF), 0);
            lv_label_set_text(label_, sub_text_.c_str());
        }
        if (show != sub_shown_) {
            sub_shown_ = show;
            if (show) lv_obj_remove_flag(label_, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(label_, LV_OBJ_FLAG_HIDDEN);
        }
    }

    void DrawEye(int cx, float cy, const Eye& e, float blink, bool left) {
        float open = std::fmin(e.open, blink);
        float hf = std::fmax(3.f, e.h * open);
        int w = (int)e.w, ih = (int)hf;
        int x0 = cx + (int)(e.dx + cur_.shake) - w / 2, y0 = (int)(cy + e.dy) - ih / 2;
        RoundRect(x0, y0, w, ih, std::min(w, ih) / 2, WHITE);
        // top lid: black above a line from the inner corner (toward the face centre) to the outer one
        if (e.lid_in > 0.01f || e.lid_out > 0.01f) {
            for (int x = x0 - 2; x < x0 + w + 2; x++) {
                float u = (float)(x - x0) / w;              // 0 = the eye's left edge on screen
                float inner = left ? u : 1 - u;             // 1 = the inner corner
                float cover = e.lid_out + (e.lid_in - e.lid_out) * inner;
                Rect(x, y0 - 4, 1, (int)(cover * ih) + 4, BLACK);
            }
        }
        if (e.happy > 0.5f) {                               // smiling eye: cut the bottom away with a big circle
            int R = (int)(w * 0.8f);
            Circle(x0 + w / 2, y0 + (int)(ih * 0.4f) + R, R, BLACK);
        }
    }

    // ---------------- tiny rasterizer (RGB565, clipped) ----------------
    void Rect(int x, int y, int w, int h, uint16_t c) {
        int x1 = std::min(W, x + w), y1 = std::min(H, y + h);
        x = std::max(0, x); y = std::max(0, y);
        c = Dim(c);
        if (dry_) {                                         // signature only (FNV-1a over the clipped rectangle)
            for (uint32_t v : {(uint32_t)x, (uint32_t)y, (uint32_t)x1, (uint32_t)y1, (uint32_t)c})
                sig_ = (sig_ ^ v) * 16777619u;
            return;
        }
        for (int yy = y; yy < y1; yy++)
            for (int xx = x; xx < x1; xx++) buf_[yy * W + xx] = c;
    }
    void RoundRect(int x, int y, int w, int h, int r, uint16_t c) {
        r = std::min(r, std::min(w, h) / 2);
        for (int j = 0; j < h; j++) {
            int inset = 0;
            float dy = j < r ? r - j - 0.5f : (j >= h - r ? j - (h - r) + 0.5f : 0);
            if (dy > 0) inset = r - (int)std::sqrt(std::fmax(0.f, r * r - dy * dy));
            Rect(x + inset, y + j, w - 2 * inset, 1, c);
        }
    }
    void Circle(int cx, int cy, int r, uint16_t c) {
        for (int j = -r; j <= r; j++) {
            int s = (int)std::sqrt((float)(r * r - j * j));
            Rect(cx - s, cy + j, 2 * s + 1, 1, c);
        }
    }
};
