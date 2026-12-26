// Mitra head: a short log of what happened since start-up, for the voice server (2026-12-26, idea from the Ductus
// plotter's diagnostics page). The server asks for it (hidden MCP tool self.mitra.diag, mitra_head_board.cc) every
// time the head connects and keeps it in its log and in data/mitra_diag.log: a restart in a child session then shows
// up with its reason (power, crash, watchdog) and the last events before it are still in the earlier report.
// Only std + esp_timer here: mitra_motion.h uses it and is built on the PC too (mitra/tests/stubs).
#pragma once

#include <esp_timer.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

class MitraDiag {
public:
    static MitraDiag& Get() { static MitraDiag d; return d; }

    void SetBoot(const char* reason) { std::lock_guard<std::mutex> l(mu_); boot_ = reason; }

    // one event, printf style, kept with the time since start-up (the last N stay)
    void Note(const char* fmt, ...) {
        char b[96];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(b, sizeof(b), fmt, ap);
        va_end(ap);
        std::lock_guard<std::mutex> l(mu_);
        ev_[next_ % N] = {(uint32_t)(esp_timer_get_time() / 1000000), b};
        next_++;
    }

    // "boot: power on; up 1234 s; events (oldest first): [12 s] ...; [80 s] ..."
    std::string Report(const std::string& extra = "") {
        std::lock_guard<std::mutex> l(mu_);
        std::string s = "boot: " + boot_ + "; up " + std::to_string(esp_timer_get_time() / 1000000) + " s";
        if (!extra.empty()) s += "; " + extra;
        s += "; events (oldest first):";
        size_t from = next_ > N ? next_ - N : 0;
        if (next_ == 0) s += " none";
        for (size_t i = from; i < next_; i++) s += " [" + std::to_string(ev_[i % N].t) + " s] " + ev_[i % N].text + ";";
        return s;
    }

private:
    static constexpr size_t N = 24;
    struct Ev { uint32_t t = 0; std::string text; };
    std::mutex mu_;
    std::string boot_ = "unknown";
    Ev ev_[N];
    size_t next_ = 0;
};
