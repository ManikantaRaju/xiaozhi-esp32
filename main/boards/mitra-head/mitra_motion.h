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
#include <mutex>
#include <string>
#include <vector>
#include <deque>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <algorithm>
#include <esp_timer.h>

#include "config.h"
#include "mitra_glyphs.h"

class MitraMotion {
public:
    // A5 zone, robot coordinates (mm). y0 = the v8 robot's own near limit (clip).
    static constexpr float ZX0 = -105, ZX1 = 105, ZY0 = 192, ZY1 = 336;
    static constexpr float CX = 0, CY = 264;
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
        xTaskCreatePinnedToCore([](void* p) { static_cast<MitraMotion*>(p)->Loop(); }, "mitra_link", 6144, this, 4, nullptr, 0);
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
    static bool PlanGlyph(const std::string& name, float x, float y, float size, std::vector<std::string>& out, std::string& err) {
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

    static float TextWidth(const std::string& t, float size) {
        float gap = 0.25f * size, w = 0;
        for (size_t i = 0; i < t.size(); i++) {
            w += t[i] == ' ' ? 0.5f * size : Width(std::string(1, (char)toupper(t[i])), size);
            if (i + 1 < t.size()) w += gap;
        }
        return w;
    }

    // centred on the zone centre, laid out left to right for the child
    static bool PlanText(const std::string& text, float size, std::vector<std::string>& out, std::string& err) {
        for (char c : text)
            if (c != ' ' && !Find(std::string(1, (char)toupper(c)))) { err = std::string("I can only write letters and numbers, not '") + c + "'"; return false; }
        float x = CX + TextWidth(text, size) / 2, y = CY + size / 2, gap = 0.25f * size;
        for (char c : text) {
            if (c == ' ') { x -= 0.5f * size + gap; continue; }
            std::string one(1, (char)toupper(c));
            if (!PlanGlyph(one, x, y, size, out, err)) { err = "the text is too long for the paper at this size"; return false; }
            x -= Width(one, size) + gap;
        }
        return true;
    }

    // ---------------- jobs ----------------
    // Queue a job; returns "" when it starts, else why not. The drawing runs in the link task.
    std::string Submit(std::vector<std::string> lines, const std::string& what) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!job_.empty() || running_ || open_) return "busy: still drawing " + what_;
        job_.assign(lines.begin(), lines.end());
        what_ = what;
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
        return "";
    }
    bool StreamPush(const std::string& line, std::string& why) {
        while (true) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!open_) { why = result_.empty() ? "stopped" : result_; return false; }
                if (job_.size() < STREAM_MAX) { job_.push_back(line); return true; }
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
            std::string ln = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            pos = nl == std::string::npos ? text.size() : nl + 1;
            while (!ln.empty() && (ln.back() == '\r' || ln.back() == ' ')) ln.pop_back();
            if (ln.empty()) continue;
            if (ln.rfind("STROKE ", 0) != 0 && ln.rfind("CONT ", 0) != 0 && ln.rfind("SPEED ", 0) != 0 &&
                ln.rfind("MOVE ", 0) != 0 && ln != "PEN UP" && ln != "PEN DOWN" && ln != "PARK")
                return "not a drawing line: " + ln.substr(0, 20);
            staged_.push_back(ln);
        }
        if (count) *count = staged_.size();
        if (!last) return "";
        std::vector<std::string> job;
        job.swap(staged_);
        if (job.empty()) return "the drawing is empty";
        return Submit(std::move(job), what);
    }

    void Stop() { stop_ = true; }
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
    std::deque<std::string> job_;         // lines waiting for the link task (a whole job, or an open stream)
    bool open_ = false;                   // stream job: more lines may come
    std::vector<std::string> staged_;     // a server drawing while its parts arrive
    std::string what_, result_;
    bool running_ = false;
    volatile bool stop_ = false, connected_ = false;
    char line_[256];
    int len_ = 0;
    uint32_t next_id_ = 1;
    Pen pen_;
    End end_ = End::None;
    uint32_t finished_ = 0;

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
        while (uart_read_bytes(MITRA_LINK_UART, &c, 1, pdMS_TO_TICKS(ms)) == 1) {
            ms = 0;
            if (c == '\r') continue;
            if (c == '\n') {
                line_[len_] = 0;
                bool full = len_ > 0;
                len_ = 0;
                if (full) {
                    if (!strncmp(line_, "MITRA-C6", 8)) connected_ = true;   // the C6's HELLO reply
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
                if (!job_.empty() || open_) { what = what_; running_ = true; go = true; }
            }
            if (go) {
                std::string r = Run(what);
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

    // next line of the job: false = none waiting now; *done = none waiting and none will come
    bool Take(std::string& line, bool* done) {
        std::lock_guard<std::mutex> lock(mutex_);
        *done = job_.empty() && !open_;
        if (job_.empty()) return false;
        line = std::move(job_.front());
        job_.pop_front();
        return true;
    }

    std::string Run(const std::string& what) {
        std::string cur;                  // the line being sent (kept until its OK: ERR busy sends it again)
        bool have = false, no_more = false;
        int inflight = 0, free_slots = 32;
        uint32_t await_id = 0, first_id = next_id_, t0 = Ms(), last_rx = Ms(), next_ping = Ms(), sent = 0;
        uint32_t ping_seq = 0, next_status = Ms();
        bool retry_after_done = false;
        stop_ = false;
        ESP_LOGI(TAG, "%s: started", what.c_str());
        while (true) {
            uint32_t now = Ms();
            if (stop_) { stop_ = false; Send("STOP"); return what + ": stopped"; }
            if ((int32_t)(now - next_ping) >= 0) { next_ping = now + 1000; Send("PING " + std::to_string(++ping_seq)); }
            if ((int32_t)(now - next_status) >= 0) { next_status = now + 300; Send("STATUS"); }   // for the eyes
            if (!have) have = Take(cur, &no_more);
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
                        have = false;
                        sent++;
                    } else if (!strncmp(rest, "DONE", 4)) {
                        inflight--; free_slots++; retry_after_done = false;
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
