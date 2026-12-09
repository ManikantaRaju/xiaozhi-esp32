// Mitra head: the RoboSketch app's G-code stream (GRBL style) -> link protocol v2 lines for the motion board.
// Moved here from the motion board (firmware/mitra/stream.py, removed 2026-12-08): the head has the RAM and the radio.
// Pure C++ (no ESP-IDF): the BLE glue is mitra_app_link.h, PC test head/xiaozhi/tests/test_grbl.cc.
//
// - One "ok" per line, sent when the line is handled. Pen-down points go out as STROKE + CONT lines of <= 16 points
//   while they arrive (push() blocks while the motion queue is full: that paces the app). No whole stroke in RAM.
// - Paper frame, no fit: the app's paper IS the drawing area (210 x 144 mm on v8), X0 Y0 = the paper's bottom-left
//   as the child sees it -> robot x = ZX1 - X, y = ZY1 - Y.
// - A stroke that starts outside the area is skipped, one that leaves it is cut short there ([MSG:...], the job
//   goes on - an error: would fail the whole job in the app).
// - M2 / M30: park, wait until the drawing is finished, [MSG:done N drawn M skipped], then ok.
// - Realtime bytes ('!', Ctrl-X, '?') are handled by the link (they must act mid-line / mid-drawing).
#pragma once

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

class MitraGrbl {
public:
    static constexpr const char* BANNER = "Grbl 1.1h ['$' for help] Mitra";
    static constexpr int MAX_PTS = 16;          // points per STROKE / CONT line (link protocol v2)

    struct Io {
        std::function<void(const std::string&)> reply;          // one line to the app
        std::function<bool(const std::string&, std::string&)> push;   // one line to the motion board (blocks while the
                                                                       // queue is full); false + why = not drawing
        std::function<std::string()> finish;                    // no more lines: wait until drawn, "" or why it failed
    };

    MitraGrbl(Io io, float zx0, float zx1, float zy0, float zy1)
        : io_(std::move(io)), zx0_(zx0), zx1_(zx1), zy0_(zy0), zy1_(zy1) { NewJob(); }

    float PaperW() const { return zx1_ - zx0_; }
    float PaperH() const { return zy1_ - zy0_; }

    // after a stop / disconnect: forget the job (the link has stopped the motion board)
    void NewJob() {
        x_ = y_ = 0; scale_ = 1; absolute_ = true; down_ = false;
        pts_.clear(); sent_ = false; cut_ = false; started_ = false; failed_.clear();
        drawn_ = skipped_ = strokes_ = 0;
    }

    // one complete line from the app
    void Line(std::string s) {
        Strip(s);
        std::string u = s;
        for (auto& c : u) c = (char)toupper((unsigned char)c);
        if (!u.empty() && u[0] == '$') { Dollar(u); io_.reply("ok"); return; }
        std::string cmd;
        float v[3];
        bool has[3];
        if (!Parse(u, cmd, v, has)) { io_.reply("ok"); return; }    // empty / comment
        if (cmd == "M2" || cmd == "M30") { End(); return; }          // also after a failure: it starts a clean job
        if (!failed_.empty()) { io_.reply("error:9 (" + failed_ + ")"); return; }
        enum { X, Y, Z };
        if (cmd == "G0" || cmd == "G1") {
            if (has[Z] && !has[X] && !has[Y]) Pen(v[Z] * scale_ <= 0);
            else {
                if (has[Z] && v[Z] * scale_ > 0) Pen(false);         // lift first, then move
                if (has[X]) x_ = absolute_ ? v[X] * scale_ : x_ + v[X] * scale_;
                if (has[Y]) y_ = absolute_ ? v[Y] * scale_ : y_ + v[Y] * scale_;
                if (down_) Point();
                if (has[Z] && v[Z] * scale_ <= 0) Pen(true);         // move, then lower
            }
        } else if (cmd == "G20") scale_ = 25.4f;
        else if (cmd == "G21") scale_ = 1;
        else if (cmd == "G90") absolute_ = true;
        else if (cmd == "G91") absolute_ = false;
        else if (cmd == "G92") {
            if (has[X]) x_ = v[X] * scale_;
            if (has[Y]) y_ = v[Y] * scale_;
        } else if (cmd == "M3") Pen(true);
        else if (cmd == "M5") Pen(false);
        // anything else (F-only lines, G4, other machines' M-codes): ignored
        if (!failed_.empty()) { io_.reply("error:9 (" + failed_ + ")"); return; }
        io_.reply("ok");
    }

    // '?' (the link calls it with the motion board's state)
    std::string Status(bool busy) const {
        char b[96];
        snprintf(b, sizeof(b), "<%s|MPos:%.2f,%.2f,%.2f|FS:0,0>", busy ? "Run" : "Idle", x_, y_, down_ ? 0.0f : 5.0f);
        return b;
    }

private:
    Io io_;
    float zx0_, zx1_, zy0_, zy1_;
    float x_, y_, scale_;
    bool absolute_, down_;
    std::vector<float> pts_;      // robot mm, the piece not yet sent (x, y pairs)
    bool sent_, cut_, started_;   // sent_: this stroke's STROKE line went out; cut_: ignore points until pen up
    std::string failed_;          // the motion board stopped / failed: every line answers error until the next job
    int drawn_, skipped_, strokes_;

    static void Strip(std::string& s) {
        size_t c = s.find(';');
        if (c != std::string::npos) s.erase(c);
        size_t a;
        while ((a = s.find('(')) != std::string::npos) {
            size_t b = s.find(')', a);
            if (b == std::string::npos) { s.erase(a); break; }
            s.erase(a, b - a + 1);
        }
    }

    // "G01 X1.5 Y2" -> cmd "G1", X / Y / Z. Words may also be glued ("G1X1.5Y2").
    static bool Parse(const std::string& u, std::string& cmd, float v[3], bool has[3]) {
        has[0] = has[1] = has[2] = false;
        cmd.clear();
        size_t i = 0, n = u.size();
        while (i < n) {
            while (i < n && isspace((unsigned char)u[i])) i++;
            if (i >= n) break;
            char L = u[i++];
            size_t j = i;                               // plain decimal only: strtof would read "0X1" (G0X1) as hex
            if (j < n && (u[j] == '-' || u[j] == '+')) j++;
            while (j < n && (isdigit((unsigned char)u[j]) || u[j] == '.')) j++;
            if (j == i || (j == i + 1 && !isdigit((unsigned char)u[i]))) continue;   // a letter without a number
            float f = strtof(u.substr(i, j - i).c_str(), nullptr);
            i = j;
            if ((L == 'G' || L == 'M') && cmd.empty()) cmd = std::string(1, L) + std::to_string((int)f);
            else if (L == 'X') { v[0] = f; has[0] = true; }
            else if (L == 'Y') { v[1] = f; has[1] = true; }
            else if (L == 'Z') { v[2] = f; has[2] = true; }
        }
        if (cmd.empty() && (has[0] || has[1] || has[2])) cmd = "G1";   // bare coordinates: modal move (G1 is enough
        return !cmd.empty();                                            // for plotter files)
    }

    bool InZone(float x, float y) const { return x >= zx0_ && x <= zx1_ && y >= zy0_ && y <= zy1_; }

    void Pen(bool down) {
        if (down && !down_) {
            strokes_++;
            pts_.clear(); sent_ = false; cut_ = false;
            down_ = true;
            Point();
        } else if (!down && down_) {
            Flush(true);
            if (sent_) drawn_++;
            down_ = false;
        }
    }

    void Point() {
        if (cut_ || !failed_.empty()) return;
        float rx = zx1_ - x_, ry = zy1_ - y_;
        if (!InZone(rx, ry)) {
            char b[96];
            if (sent_ || pts_.size() >= 4) {          // part of it is drawn / ready: draw that, stop the stroke here
                Flush(true);
                snprintf(b, sizeof(b), "[MSG:stroke %d cut short: (%.1f, %.1f) is off the paper]", strokes_, x_, y_);
                if (sent_) drawn_++;
                else skipped_++;
            } else {
                snprintf(b, sizeof(b), "[MSG:stroke %d skipped: (%.1f, %.1f) is off the paper]", strokes_, x_, y_);
                skipped_++;
            }
            pts_.clear();
            cut_ = true;
            sent_ = false;                            // counted already: Pen(false) must not count it again
            io_.reply(b);
            return;
        }
        size_t k = pts_.size();
        if (k >= 2 && fabsf(rx - pts_[k - 2]) <= 0.05f && fabsf(ry - pts_[k - 1]) <= 0.05f) return;   // repeated point
        pts_.push_back(rx);
        pts_.push_back(ry);
        if ((int)pts_.size() / 2 >= MAX_PTS) Flush(false);
    }

    // send the waiting points: STROKE (first piece, >= 2 points) or CONT (goes on from the last point sent)
    void Flush(bool last) {
        int n = (int)pts_.size() / 2;
        if (n == 0 || (!sent_ && n < 2)) { if (last) pts_.clear(); return; }
        std::string ln = sent_ ? "CONT" : "STROKE";
        char b[32];
        for (int i = 0; i < n; i++) {
            snprintf(b, sizeof(b), " %.2f %.2f", pts_[2 * i], pts_[2 * i + 1]);
            ln += b;
        }
        pts_.clear();                                 // the next CONT goes on from the C6's tail point (not repeated)
        if (Push(ln)) sent_ = true;
    }

    bool Push(const std::string& ln) {
        std::string why;
        started_ = true;
        if (!io_.push(ln, why)) { failed_ = why.empty() ? "the drawing was stopped" : why; return false; }
        return true;
    }

    void End() {
        if (down_) { Flush(true); if (sent_) drawn_++; down_ = false; }
        std::string err = failed_;
        if (err.empty() && started_) {
            Push("PARK");
            err = failed_.empty() ? io_.finish() : failed_;
        }
        char b[96];
        if (err.empty()) {
            snprintf(b, sizeof(b), "[MSG:done %d drawn %d skipped]", drawn_, skipped_);
            io_.reply(b);
            NewJob();
            io_.reply("ok");
        } else {
            io_.reply("[MSG:not finished: " + err + "]");
            NewJob();
            io_.reply("error:9 (" + err + ")");
        }
    }

    void Dollar(const std::string& u) {
        char b[64];
        if (u == "$I") io_.reply("[VER:1.1h.Mitra:head]");
        else if (u == "$$") {
            snprintf(b, sizeof(b), "[MSG:paper %.0f x %.0f mm]", PaperW(), PaperH());
            io_.reply(b);
        }
        // $X (unlock), $H (no homing: absolute sensors) and the rest: just ok
    }
};
