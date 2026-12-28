// Mitra head -> motion board (ESP32-C6) over UART, link protocol v2 (MitraByj firmware/docs/HEAD_LINK.md).
// The head plans every stroke (stroke library mitra_glyphs.h = head/tools/make_glyphs.py in MitraByj), checks every
// point against the A5 zone, splits strokes into STROKE lines of <= 16 points and streams them with flow control:
// one line waits for its "<id> OK free=n"; while free <= 2 it waits for a DONE; ERR busy -> the same line again after
// the next DONE; any other ERR / EVT -> STOP. PING every 1 s while a job runs (the C6 stops on its own after 3 s
// without a line). Same logic as head/mitra_head_m2/mitra_head_m2.ino, which passed all milestone 1-2 tests.
#pragma once

#include <driver/uart.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <deque>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <algorithm>
#include <esp_timer.h>
#include <esp_heap_caps.h>

// Drawing lines live in PSRAM. Each line is a small string (< 1 KB), and this build puts every allocation <= 1 KB in
// internal RAM (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=1024): a 207-line server drawing ("three apples", 2026-12-15) took
// the head's free internal RAM down to 228 bytes. Wi-Fi, audio and LVGL need that RAM.
template <class T>
struct MitraPsramAlloc {
    using value_type = T;
    MitraPsramAlloc() = default;
    template <class U> MitraPsramAlloc(const MitraPsramAlloc<U>&) {}
    T* allocate(size_t n) {
        void* p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!p) p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_8BIT);    // no PSRAM left: internal, as before
        if (!p) abort();                                                  // (no C++ exceptions in this build)
        return static_cast<T*>(p);
    }
    void deallocate(T* p, size_t) { heap_caps_free(p); }
    template <class U> bool operator==(const MitraPsramAlloc<U>&) const { return true; }
    template <class U> bool operator!=(const MitraPsramAlloc<U>&) const { return false; }
};
using MitraLine = std::basic_string<char, std::char_traits<char>, MitraPsramAlloc<char>>;

#include "config.h"
#include "mitra_diag.h"
#include "mitra_glyphs.h"

class MitraMotion {
public:
    // A5 zone, robot coordinates (mm) = the motion board's AREA. v9 arms (2026-12-17): y 89.5..228 (v8 was 192..336).
    static constexpr float ZX0 = -105, ZX1 = 105, ZY0 = 89.5f, ZY1 = 228;
    static constexpr float CX = 0, CY = 158.75f;
    // ready pose (decision 2026-12-25): every voice / server drawing ends here, pen up: near edge centre, out of the
    // child's way, and the next drawing starts from a known place (= the lessons' LOOK_XY, mathdraw.py)
    static constexpr float READY_X = 0, READY_Y = 93;
    static constexpr int MAX_PTS = 16;

    static MitraMotion& Get() { static MitraMotion m; return m; }

    void Start() {
        uart_config_t cfg = {};
        cfg.baud_rate = MITRA_LINK_BAUD;
        cfg.data_bits = UART_DATA_8_BITS;
        cfg.parity = UART_PARITY_DISABLE;
        cfg.stop_bits = UART_STOP_BITS_1;
        cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        cfg.source_clk = UART_SCLK_DEFAULT;
        ESP_ERROR_CHECK(uart_driver_install(MITRA_LINK_UART, 2048, 1024, 0, nullptr, 0));
        ESP_ERROR_CHECK(uart_param_config(MITRA_LINK_UART, &cfg));
        ESP_ERROR_CHECK(uart_set_pin(MITRA_LINK_UART, MITRA_LINK_TX, MITRA_LINK_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
        // stack in PSRAM (2026-12-24): internal RAM is the tight one (lowest free 6.4 KB around a photo); this task only
        // talks UART and plans lines (no flash access, which a PSRAM stack would not survive). Used ~1.6 KB of 6 KB.
        if (xTaskCreatePinnedToCoreWithCaps([](void* p) { static_cast<MitraMotion*>(p)->Loop(); }, "mitra_link", 6144,
                                            this, 4, nullptr, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            xTaskCreatePinnedToCore([](void* p) { static_cast<MitraMotion*>(p)->Loop(); }, "mitra_link", 6144, this, 4,
                                    nullptr, 0);
    }

    // ---------------- planning (validates everything before anything is sent) ----------------
    static const MitraGlyph* Find(const std::string& name) {
        for (int i = 0; i < MITRA_NGLYPHS; i++)
            if (strcasecmp(MITRA_GLYPHS[i].name, name.c_str()) == 0) return &MITRA_GLYPHS[i];
        return nullptr;
    }
    static float Width(const std::string& name, float size) {
        auto g = Find(name);
        return g ? g->width / 1000.0f * size : 0;
    }
    static bool InZone(float x, float y) { return x >= ZX0 && x <= ZX1 && y >= ZY0 && y <= ZY1; }

    // (x, y) = the glyph's bottom-left AS THE CHILD SEES IT (robot coordinates): the child sits opposite the robot,
    // so the child's right = robot -x and the child's up = robot -y.
    // dotted = DOTS lines (link v2 + DOTS, 2026-12-09): dots every DotMm(size) along each stroke, in the same stroke
    // order and direction, for the child to trace over. Otherwise STROKE + CONT lines.
    static float DotMm(float size) { return std::max(3.0f, 0.13f * size); }

    static bool PlanGlyph(const std::string& name, float x, float y, float size, std::vector<std::string>& out, std::string& err,
                          bool dotted = false) {
        auto g = Find(name);
        if (!g) { err = "no stroke shape for '" + name + "'"; return false; }
        const int16_t* d = g->data;
        int ns = *d++;
        const int16_t* p = d;
        for (int s = 0; s < ns; s++) {
            int n = *p++;
            for (int i = 0; i < n; i++, p += 2) {
                if (!InZone(x - p[0] / 1000.0f * size, y - p[1] / 1000.0f * size)) { err = "it would not fit on the paper"; return false; }
            }
        }
        p = d;
        char buf[24];
        if (dotted) {
            for (int s = 0; s < ns; s++) {
                int n = *p++;
                std::vector<float> pts;
                for (int i = 0; i < n; i++) {
                    pts.push_back(x - p[2 * i] / 1000.0f * size);
                    pts.push_back(y - p[2 * i + 1] / 1000.0f * size);
                }
                DotsLines(pts, DotMm(size), out);
                p += 2 * n;
            }
            return true;
        }
        for (int s = 0; s < ns; s++) {
            int n = *p++;
            int start = 0;
            bool first = true;
            while (true) {
                int end = std::min(n, start + MAX_PTS);
                std::string line = first ? "STROKE" : "CONT";   // CONT: pen stays down, continues from the last point
                first = false;
                for (int i = start; i < end; i++) {
                    snprintf(buf, sizeof(buf), " %.1f %.1f", x - p[2 * i] / 1000.0f * size, y - p[2 * i + 1] / 1000.0f * size);
                    line += buf;
                }
                out.push_back(line);
                if (end >= n) break;
                start = end;              // CONT goes on from the previous piece's last point (not repeated)
            }
            p += 2 * n;
        }
        return true;
    }

    // one stroke (x, y pairs) -> dots every `step` mm along it (its start, then by arc length; its end if the last
    // gap is more than half a step), skipping a dot that lands on an earlier one (closed shapes run over their
    // start) -> DOTS lines of <= MAX_PTS points
    static void DotsLines(const std::vector<float>& pts, float step, std::vector<std::string>& out) {
        std::vector<float> dots;
        auto add = [&](float px, float py) {
            for (size_t k = 0; k < dots.size(); k += 2)
                if (std::hypot(dots[k] - px, dots[k + 1] - py) < 0.5f * step) return;
            dots.push_back(px);
            dots.push_back(py);
        };
        if (pts.size() < 2) return;
        add(pts[0], pts[1]);
        float carry = 0;                      // distance walked since the last dot
        for (size_t i = 2; i + 1 < pts.size(); i += 2) {
            float x0 = pts[i - 2], y0 = pts[i - 1], dx = pts[i] - x0, dy = pts[i + 1] - y0;
            float len = std::hypot(dx, dy), t = step - carry;
            while (t <= len) {
                add(x0 + dx * t / len, y0 + dy * t / len);
                t += step;
            }
            carry = len - (t - step);
        }
        if (carry > 0.5f * step) add(pts[pts.size() - 2], pts.back());
        char buf[24];
        for (size_t k = 0; k < dots.size(); k += 2 * MAX_PTS) {
            std::string line = "DOTS";
            for (size_t j = k; j < std::min(dots.size(), k + 2 * MAX_PTS); j += 2) {
                snprintf(buf, sizeof(buf), " %.1f %.1f", dots[j], dots[j + 1]);
                line += buf;
            }
            out.push_back(line);
        }
    }

    static float TextWidth(const std::string& t, float size) {
        float gap = 0.25f * size, w = 0;
        for (size_t i = 0; i < t.size(); i++) {
            w += t[i] == ' ' ? 0.5f * size : Width(std::string(1, (char)toupper(t[i])), size);
            if (i + 1 < t.size()) w += gap;
        }
        return w;
    }

    // centred on (cx, cy) (default: the zone centre), laid out left to right for the child
    static bool PlanText(const std::string& text, float size, std::vector<std::string>& out, std::string& err,
                         bool dotted = false, float cx = CX, float cy = CY) {
        for (char c : text)
            if (c != ' ' && !Find(std::string(1, (char)toupper(c)))) { err = std::string("I can only write letters and numbers, not '") + c + "'"; return false; }
        float x = cx + TextWidth(text, size) / 2, y = cy + size / 2, gap = 0.25f * size;
        for (char c : text) {
            if (c == ' ') { x -= 0.5f * size + gap; continue; }
            std::string one(1, (char)toupper(c));
            if (!PlanGlyph(one, x, y, size, out, err, dotted)) { err = "the text is too long for the paper at this size"; return false; }
            x -= Width(one, size) + gap;
        }
        return true;
    }

    // ---------------- jobs ----------------
    // Queue a job; returns "" when it starts, else why not. The drawing runs in the link task.
    std::string Submit(std::vector<std::string> lines, const std::string& what) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!job_.empty() || running_ || open_) return "busy: still drawing " + what_;
        for (auto& l : lines) job_.emplace_back(l.data(), l.size());
        AddReady(job_);
        what_ = what;
        result_ = "";
        resume_.clear();
        return "";
    }

    // "Carry on" after "stop" (2026-12-26, idea from the Ductus plotter's "start from point"): the rest of the last
    // stopped voice / server drawing, from the start of the stroke it stopped in. "" = started, else why not.
    std::string Resume() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!job_.empty() || running_ || open_) return "busy: still drawing " + what_;
        if (resume_.empty()) return "there is no stopped drawing to carry on with";
        job_.swap(resume_);
        resume_.clear();
        what_ = resume_what_;
        result_ = "";
        return "";
    }

    // ---------------- open-ended stream (the app's G-code, mitra_app_link.h) ----------------
    // StreamBegin, then StreamPush line by line (blocks while STREAM_MAX lines wait: that paces the app), StreamEnd
    // when the job is complete (StreamWait: until it is drawn). A stop / failure closes the stream: pushes then fail.
    static constexpr size_t STREAM_MAX = 48;
    std::string StreamBegin(const std::string& what) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!job_.empty() || running_ || open_) return "busy: still drawing " + what_;
        open_ = true;
        what_ = what;
        result_ = "";
        resume_.clear();                     // the app's drawing: a stopped voice drawing is not carried on after it
        return "";
    }
    bool StreamPush(const std::string& line, std::string& why) {
        while (true) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!open_) { why = result_.empty() ? "stopped" : result_; return false; }
                if (job_.size() < STREAM_MAX) { job_.emplace_back(line.data(), line.size()); return true; }
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    void StreamEnd() { std::lock_guard<std::mutex> lock(mutex_); open_ = false; }
    // after StreamEnd: wait until everything is drawn; "" = done, else why not
    std::string StreamWait() {
        while (Busy()) vTaskDelay(pdMS_TO_TICKS(20));
        std::string r = Result();
        return r.find("done") != std::string::npos ? "" : r;
    }
    // A drawing planned on the voice server (drawing engine) arrives as protocol v2 lines in parts. first=true starts
    // a new drawing, last=true hands it to the link task. Returns "" or why not.
    std::string Queue(const std::string& text, bool first, bool last, const std::string& what, size_t* count) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (first) staged_.clear();
            if (!job_.empty() || running_ || open_) return "busy: still drawing " + what_;
        }
        size_t pos = 0;
        while (pos < text.size()) {
            size_t nl = text.find('\n', pos);
            size_t end = nl == std::string::npos ? text.size() : nl;
            size_t b = pos;
            pos = nl == std::string::npos ? text.size() : nl + 1;
            while (end > b && (text[end - 1] == '\r' || text[end - 1] == ' ')) end--;
            if (end == b) continue;
            std::string_view ln(text.data() + b, end - b);
            auto starts = [&](const char* p) { return ln.substr(0, strlen(p)) == p; };
            if (!starts("STROKE ") && !starts("CONT ") && !starts("SPEED ") && !starts("DOTS ") && !starts("MOVE ") &&
                ln != "PEN UP" && ln != "PEN DOWN" && ln != "PARK") {
                std::lock_guard<std::mutex> lock(mutex_);
                staged_.clear();
                return "not a drawing line: " + std::string(ln.substr(0, 20));
            }
            std::lock_guard<std::mutex> lock(mutex_);
            staged_.emplace_back(ln.data(), ln.size());       // PSRAM (MitraLine)
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (count) *count = staged_.size();
        if (!last) return "";
        if (staged_.empty()) return "the drawing is empty";
        if (!job_.empty() || running_ || open_) { staged_.clear(); return "busy: still drawing " + what_; }
        job_.swap(staged_);                                    // hand over without a second copy
        staged_.clear();
        AddReady(job_);
        what_ = what;
        result_ = "";
        resume_.clear();
        return "";
    }

    void Stop() { stop_ = true; }

    // What the child said (speech recognition text) is just "stop": "Stop!", "Hey Kira, stop it", "Mitra stop please".
    // The head then stops at once without waiting for the LLM (it missed "Hey Kira, stop" in ~1 of 3 test runs,
    // 2026-12-09). Only short utterances made of these words, so "don't stop" or "stop drawing the sun and draw a cat"
    // are left to the LLM.
    static bool IsStopCommand(const std::string& text) {
        static const char* kOk[] = {"stop", "it", "please", "now", "hey", "kira", "keira", "hekira", "heykira", "mitra",
                                    "okay", "ok", "drawing", "the", "robot", "no", "can", "you"};
        std::string w;
        int words = 0;
        bool stop = false, ok = true;
        auto end_word = [&]() {
            if (w.empty()) return;
            words++;
            if (w == "stop" || w == "stopp" || w == "stopped") stop = true;
            bool known = w == "stopp" || w == "stopped";
            for (auto k : kOk) known = known || w == k;
            ok = ok && known;
            w.clear();
        };
        for (char c : text) {
            if (isalpha((unsigned char)c)) w += (char)tolower((unsigned char)c);
            else if (c != '\'') end_word();
        }
        end_word();
        return stop && ok && words <= 5;
    }
    bool Busy() { std::lock_guard<std::mutex> lock(mutex_); return running_ || !job_.empty() || open_; }
    std::string Result() { std::lock_guard<std::mutex> lock(mutex_); return result_; }
    bool Connected() const { return connected_; }

    // For the eyes: the pen while a job runs (STATUS every 300 ms; robot mm, valid = the C6 knew it), and a count of
    // finished jobs with how the last one ended (done / stopped / failed).
    struct Pen { bool valid = false, down = false; float x = 0, y = 0; };
    Pen GetPen() { std::lock_guard<std::mutex> lock(mutex_); return pen_; }
    enum class End { None, Done, Stopped, Failed };
    uint32_t Finished(End* how) { std::lock_guard<std::mutex> lock(mutex_); if (how) *how = end_; return finished_; }

private:
    static constexpr const char* TAG = "MitraMotion";
    std::mutex mutex_;
    using Lines = std::deque<MitraLine, MitraPsramAlloc<MitraLine>>;   // all in PSRAM (see MitraPsramAlloc)
    Lines job_;                           // lines waiting for the link task (a whole job, or an open stream)
    bool open_ = false;                   // stream job: more lines may come
    Lines staged_;                        // a server drawing while its parts arrive
    // for "carry on" (Resume): a copy of the running job (not the app's stream), which of its lines the C6 finished
    // (link task only), and the rest of a stopped job with its name
    Lines hist_;
    std::vector<bool> done_;
    std::deque<std::pair<uint32_t, size_t>> sent_;     // id -> hist_ index, lines the C6 took but has not finished
    size_t taken_ = 0;
    Lines resume_;
    std::string resume_what_;
    std::string what_, result_;
    bool running_ = false;
    volatile bool stop_ = false, connected_ = false;
    char line_[256];
    int len_ = 0;
    uint32_t next_id_ = 1;
    Pen pen_;
    End end_ = End::None;
    uint32_t finished_ = 0;

    // a job that ends with drawing (not PARK, not already a MOVE) gets a pen-up travel to the ready pose. The app's
    // stream jobs do not pass here (RoboSketch keeps its own behaviour).
    static void AddReady(Lines& job) {
        if (job.empty()) return;
        std::string_view last(job.back().data(), job.back().size());
        auto is = [&](const char* p) { return last.substr(0, strlen(p)) == p; };
        if (is("STROKE ") || is("CONT ") || is("DOTS ") || is("SQUARE ")) {
            char b[32];
            int n = snprintf(b, sizeof(b), "MOVE %.1f %.1f", READY_X, READY_Y);
            job.emplace_back(b, (size_t)n);
        }
    }

    // "STATUS busy pen=down x=12.3 y=250.0 free=30"
    void ParseStatus(const char* s) {
        Pen p;
        p.down = strstr(s, "pen=down") != nullptr;
        const char* x = strstr(s, " x=");
        const char* y = strstr(s, " y=");
        if (x && y && x[3] != '?' && y[3] != '?') { p.valid = true; p.x = strtof(x + 3, nullptr); p.y = strtof(y + 3, nullptr); }
        std::lock_guard<std::mutex> lock(mutex_);
        pen_ = p;
    }

    static uint32_t Ms() { return (uint32_t)(esp_timer_get_time() / 1000); }

    void Send(const std::string& s) {
        uart_write_bytes(MITRA_LINK_UART, s.data(), s.size());
        uart_write_bytes(MITRA_LINK_UART, "\n", 1);
    }

    // one line from the C6 (non-blocking, waits up to ms)
    bool ReadLine(int ms) {
        uint8_t c;
        // wait at least one tick: with the 100 Hz tick, pdMS_TO_TICKS(5) is 0, and the job loop spun without a pause at
        // priority 4 on core 0 (task watchdog "IDLE0" during every drawing, 2026-12-15)
        TickType_t wait = ms > 0 ? std::max<TickType_t>(1, pdMS_TO_TICKS(ms)) : 0;
        while (uart_read_bytes(MITRA_LINK_UART, &c, 1, wait) == 1) {
            wait = 0;
            if (c == '\r') continue;
            if (c == '\n') {
                line_[len_] = 0;
                bool full = len_ > 0;
                len_ = 0;
                if (full) {
                    if (!strncmp(line_, "MITRA-C6", 8)) {          // the C6's HELLO reply
                        if (!connected_) MitraDiag::Get().Note("motion board: %.60s", line_);
                        connected_ = true;
                    }
                    return true;
                }
                continue;
            }
            if (len_ < (int)sizeof(line_) - 1) line_[len_++] = (char)c;
        }
        return false;
    }

    void Loop() {
        Send("HELLO");
        uint32_t hello_at = Ms();
        while (true) {
            std::string what;
            bool go = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!job_.empty() || open_) {
                    what = what_;
                    running_ = true;
                    go = true;
                    if (open_) hist_.clear();     // a stream (the app) is not carried on
                    else hist_ = job_;
                    done_.assign(hist_.size(), false);
                    sent_.clear();
                    taken_ = 0;
                }
            }
            if (go) {
                std::string r = Run(what);
                MitraDiag::Get().Note("%s", r.c_str());
                std::lock_guard<std::mutex> lock(mutex_);
                result_ = r;
                end_ = r.find(": stopped") != std::string::npos ? End::Stopped
                     : r.find(" failed") != std::string::npos ? End::Failed : End::Done;
                finished_++;
                pen_.valid = false;
                job_.clear();                 // stopped / failed: drop what is left, close a stream
                open_ = false;
                running_ = false;
                continue;
            }
            if (stop_) { stop_ = false; Send("STOP"); }
            if (ReadLine(20)) ESP_LOGI(TAG, "C6: %s", line_);
            // say HELLO until the C6 answers with its version: it may still be booting, and the first bytes after a
            // reset can be garbled (board 2026-11-28: three "ERR" replies to the first HELLO)
            if (!connected_ && Ms() - hello_at > 3000) { Send("HELLO"); hello_at = Ms(); }
        }
    }

    // after a stop: the job from the start of the stroke it stopped in (a stroke cut into STROKE + CONT lines goes back
    // to its STROKE: the pen retraces a little), with the last SPEED before it; nothing if no drawing is left
    void KeepRest(const std::string& what) {
        size_t r = 0;
        while (r < hist_.size() && done_[r]) r++;
        auto starts = [&](size_t i, const char* p) { return hist_[i].compare(0, strlen(p), p) == 0; };
        while (r > 0 && r < hist_.size() && starts(r, "CONT ")) r--;
        bool drawing = false;
        for (size_t i = r; i < hist_.size() && !drawing; i++)
            drawing = starts(i, "STROKE ") || starts(i, "CONT ") || starts(i, "DOTS ") || starts(i, "SQUARE ");
        std::lock_guard<std::mutex> lock(mutex_);
        resume_.clear();
        if (!drawing) return;
        for (size_t i = r; i-- > 0;)
            if (starts(i, "SPEED ")) { resume_.push_back(hist_[i]); break; }
        resume_.insert(resume_.end(), hist_.begin() + r, hist_.end());
        const std::string tag = " (carried on)";
        resume_what_ = what.size() >= tag.size() && what.compare(what.size() - tag.size(), tag.size(), tag) == 0
                           ? what : what + tag;
        ESP_LOGI(TAG, "%s: %u of %u lines left to carry on", what.c_str(), (unsigned)(hist_.size() - r),
                 (unsigned)hist_.size());
    }

    // next line of the job: false = none waiting now; *done = none waiting and none will come
    bool Take(std::string& line, bool* done) {
        std::lock_guard<std::mutex> lock(mutex_);
        *done = job_.empty() && !open_;
        if (job_.empty()) return false;
        line.assign(job_.front().data(), job_.front().size());
        job_.pop_front();
        return true;
    }

    std::string Run(const std::string& what) {
        std::string cur;                  // the line being sent (kept until its OK: ERR busy sends it again)
        bool have = false, no_more = false;
        int inflight = 0, free_slots = 32;
        uint32_t await_id = 0, first_id = next_id_, t0 = Ms(), last_rx = Ms(), next_ping = Ms(), sent = 0;
        uint32_t ping_seq = 0, next_status = Ms();
        bool retry_after_done = false, inked = false;
        size_t cur_idx = 0;
        int resent = 0;                   // the current line was sent again after a garbled-line ERR
        stop_ = false;
        ESP_LOGI(TAG, "%s: started", what.c_str());
        while (true) {
            uint32_t now = Ms();
            if (stop_) { stop_ = false; Send("STOP"); KeepRest(what); return what + ": stopped"; }
            if ((int32_t)(now - next_ping) >= 0) { next_ping = now + 1000; Send("PING " + std::to_string(++ping_seq)); }
            // for the eyes; every 100 ms until the pen first touches the paper (time to first ink, below)
            if ((int32_t)(now - next_status) >= 0) { next_status = now + (inked ? 300 : 100); Send("STATUS"); }
            if (!have && (have = Take(cur, &no_more))) cur_idx = taken_++;
            if (have && !await_id && free_slots > 2 && !retry_after_done) {
                await_id = next_id_++;
                Send(std::to_string(await_id) + " " + cur);
            }
            if (ReadLine(5)) {
                last_rx = Ms();
                char* sp = strchr(line_, ' ');
                if (!strncmp(line_, "PONG", 4)) {
                } else if (!strncmp(line_, "STATUS ", 7)) {
                    ParseStatus(line_);
                    // decision 2026-12-25: time to first ink <= 2.5 s (job start -> pen on paper, +-0.1 s polling)
                    if (!inked && strstr(line_, "pen=down")) {
                        inked = true;
                        ESP_LOGI("MitraInk", "%s: first ink %u ms after the job started", what.c_str(), (unsigned)(Ms() - t0));
                    }
                } else if (!strncmp(line_, "EVT ", 4)) {
                    ESP_LOGW(TAG, "C6: %s", line_);
                    Send("STOP");
                    return what + " failed: " + std::string(line_ + 4);
                } else if (isdigit((unsigned char)line_[0]) && sp) {
                    uint32_t id = strtoul(line_, nullptr, 10);
                    const char* rest = sp + 1;
                    if (!strncmp(rest, "OK", 2) && id == await_id) {
                        const char* f = strstr(rest, "free=");
                        free_slots = f ? atoi(f + 5) : free_slots - 1;
                        await_id = 0;
                        if (cur.rfind("SPEED", 0) != 0) inflight++;
                        resent = 0;
                        if (cur_idx < done_.size()) {             // for "carry on": SPEED is done at once
                            if (cur.rfind("SPEED", 0) == 0) done_[cur_idx] = true;
                            else sent_.emplace_back(id, cur_idx);
                        }
                        have = false;
                        sent++;
                    } else if (!strncmp(rest, "DONE", 4)) {
                        inflight--; free_slots++; retry_after_done = false;
                        for (auto it = sent_.begin(); it != sent_.end(); ++it)
                            if (it->first == id) { done_[it->second] = true; sent_.erase(it); break; }
                    } else if ((!strncmp(rest, "ERR args", 8) || !strncmp(rest, "ERR unknown", 11)) && id == await_id &&
                               resent == 0) {
                        // a garbled line (2026-12-28: "ERR args" at the start of 3 jobs, noise on the link while the
                        // speaker starts): the C6 did not run it, so the same line goes again once with a new id
                        ESP_LOGW(TAG, "C6: %s -> sending the line again", line_);
                        MitraDiag::Get().Note("link: garbled line, sent again (%.30s)", rest);
                        await_id = 0;
                        resent = 1;
                    } else if (!strncmp(rest, "ERR busy", 8) && id == await_id) {
                        await_id = 0; next_id_--; retry_after_done = inflight > 0;
                        if (!inflight) vTaskDelay(pdMS_TO_TICKS(100));
                    } else if (!strncmp(rest, "ERR", 3) && id >= first_id) {
                        ESP_LOGW(TAG, "C6: %s", line_);
                        Send("STOP");
                        return what + " failed: " + std::string(rest + 4);
                    }
                } else {
                    ESP_LOGI(TAG, "C6: %s", line_);
                }
            }
            if (!have && no_more && inflight <= 0 && !await_id) {
                char b[96];
                snprintf(b, sizeof(b), "%s: done in %.1f s (%u commands)", what.c_str(), (Ms() - t0) / 1000.0f, (unsigned)sent);
                ESP_LOGI(TAG, "%s", b);
                return b;
            }
            if (Ms() - last_rx > 10000) { Send("STOP"); return what + " failed: the motion board does not answer"; }
        }
    }
};
