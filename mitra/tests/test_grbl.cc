// PC test of mitra_grbl.h (the app's G-code stream on the head). Build + run in the IDF image (host g++):
//   (repo root) g++ -std=c++20 -O1 -Wall -I main/boards/mitra-head mitra/tests/test_grbl.cc -o test_grbl && ./test_grbl
//   or in the IDF image: docker run --rm -v <repo>:/h -w /h espressif/idf:release-v6.1 bash -c "g++ ... && /tmp/t"
#include "mitra_grbl.h"

#include <cassert>
#include <cstdio>
#include <sstream>

static const float ZX0 = -105, ZX1 = 105, ZY0 = 192, ZY1 = 336;   // v8 AREA

struct App {
    std::vector<std::string> replies, motion;
    bool fail = false;
    std::string finish_err;
    MitraGrbl g{MitraGrbl::Io{
        [this](const std::string& s) { replies.push_back(s); },
        [this](const std::string& s, std::string& why) { if (fail) { why = "stall"; return false; } motion.push_back(s); return true; },
        [this]() { return finish_err; }}, ZX0, ZX1, ZY0, ZY1};
    int run(const std::vector<std::string>& lines) {
        size_t before = replies.size();
        for (auto& l : lines) g.Line(l);
        int oks = 0;
        for (size_t i = before; i < replies.size(); i++) oks += replies[i] == "ok";
        return oks;
    }
    // every point the motion board would draw, per stroke (STROKE starts one, CONT continues it)
    std::vector<std::vector<std::pair<float, float>>> strokes() const {
        std::vector<std::vector<std::pair<float, float>>> out;
        for (auto& m : motion) {
            std::istringstream is(m);
            std::string w;
            is >> w;
            if (w == "STROKE") out.emplace_back();
            else if (w != "CONT") continue;
            float x, y;
            while (is >> x >> y) out.back().push_back({x, y});
        }
        return out;
    }
};

static bool near(float a, float b) { return fabsf(a - b) < 0.011f; }

static void test_job() {
    App a;
    std::vector<std::string> lines = {"G21", "G90", "G92 X0 Y0", "G0 Z5", "G0 X10 Y10", "G1 Z0", "G1 X20 Y10 F1000",
                                      "G1 X20 Y20", "G0 Z5", "G0 X50 Y50", "M3", "G1 X60 Y50", "M5", "M2"};
    int oks = a.run(lines);
    assert(oks == (int)lines.size());
    auto s = a.strokes();
    assert(s.size() == 2);
    // child's bottom-left frame: robot x = ZX1 - X, y = ZY1 - Y
    assert(near(s[0][0].first, 95) && near(s[0][0].second, 326));
    assert(near(s[0][2].first, 85) && near(s[0][2].second, 316));
    assert(a.motion.back() == "PARK");
    assert(a.replies[a.replies.size() - 2] == "[MSG:done 2 drawn 0 skipped]");
}

static void test_long_stroke_pieces() {
    App a;
    std::vector<std::string> lines = {"G0 X10 Y40", "M3"};
    for (int i = 1; i <= 100; i++) {
        char b[48];
        snprintf(b, sizeof(b), "G1 X%.2f Y%.2f", 10 + i * 0.5, 40 + 20 * sinf(i * 0.2f));
        lines.push_back(b);
    }
    assert(a.run(lines) == (int)lines.size());
    assert(a.motion.empty());                             // nothing goes out before the pen is up (no lifts mid-line)
    lines = {"M5"};
    assert(a.run(lines) == 1 && a.motion.size() == 7);    // then the whole stroke at once: 101 points / 16
    lines = {"M2"};
    assert(a.run(lines) == (int)lines.size());
    int st = 0, ct = 0;
    for (auto& m : a.motion) {
        int n = 0;
        std::istringstream is(m);
        std::string w;
        is >> w;
        float x;
        while (is >> x) n++;
        if (w == "STROKE") st++;
        if (w == "CONT") ct++;
        if (w == "STROKE" || w == "CONT") assert(n / 2 >= 1 && n / 2 <= MitraGrbl::MAX_PTS);
    }
    assert(st == 1 && ct >= 5);
    assert(a.strokes()[0].size() == 101);                 // every point once (CONT does not repeat the tail)
}

static void test_skip_and_cut() {
    App a;
    // robot x = 105 - X (paper 210 wide). Stroke 1 starts off the paper (X -20) and comes on: drawn from the edge
    // (X 0). Stroke 2 leaves (X 250 > 210) and comes back: pen up at the edge X 210, down at the edge again
    // (X 210, Y 14 on the line (250,10)-(150,20)). Stroke 3 stays on the paper. Stroke 4 is all off: skipped.
    std::vector<std::string> lines = {"G0 X-20 Y10", "M3", "G1 X10 Y10", "M5",
                                      "G0 X100 Y10", "M3", "G1 X150 Y10", "G1 X250 Y10", "G1 X150 Y20", "M5",
                                      "G0 X10 Y100", "M3", "G1 X20 Y100", "M5",
                                      "G0 X300 Y50", "M3", "G1 X320 Y50", "M5", "M2"};
    assert(a.run(lines) == (int)lines.size());
    int msgs = 0;
    for (auto& r : a.replies) msgs += r.rfind("[MSG:stroke ", 0) == 0 && r.find("goes off the paper") != std::string::npos;
    assert(msgs == 3);                                    // once per stroke that goes off (1, 2, 4)
    auto s = a.strokes();
    assert(s.size() == 4);                                // pieces: stroke 1, stroke 2 (two), stroke 3
    assert(s[0].size() == 2 && near(s[0][0].first, 105) && near(s[0][1].first, 95));
    assert(s[1].size() == 3 && near(s[1][1].first, -45) && near(s[1][2].first, -105) && near(s[1][2].second, 336 - 10));
    assert(s[2].size() == 2 && near(s[2][0].first, -105) && near(s[2][0].second, 336 - 14) && near(s[2][1].first, -45));
    assert(s[3].size() == 2);
    assert(a.replies[a.replies.size() - 2] == "[MSG:done 3 drawn 1 skipped]");
}

static void test_motion_failure() {
    App a;
    a.run({"G0 X10 Y10", "M3"});
    a.fail = true;
    for (int i = 0; i < 20; i++) a.g.Line("G1 X" + std::to_string(11 + i) + " Y10");
    a.g.Line("M5");                                        // the stroke goes out now: the failure shows here
    assert(a.replies.back().rfind("error:9", 0) == 0);
    a.g.Line("M2");                                        // the job ends with an error, the next one starts clean
    assert(a.replies.back().rfind("error:9", 0) == 0);
    a.fail = false;
    a.motion.clear();
    assert(a.run({"G0 X10 Y10", "M3", "G1 X20 Y10", "M5", "M2"}) == 5 && a.strokes().size() == 1);
}

static void test_misc() {
    App a;
    assert(a.run({"$X", "$I", "$$", "", "; comment", "(only a comment)", "F3000", "G4 P1"}) == 8);
    bool paper = false;
    for (auto& r : a.replies) paper |= r == "[MSG:paper 210 x 144 mm]";
    assert(paper);
    // inches, relative moves, glued words
    a.motion.clear();
    assert(a.run({"G20", "G0X1Y1", "M3", "G91", "G1X1", "G90", "M5", "G21", "M2"}) == 9);
    auto s = a.strokes();
    assert(s.size() == 1 && near(s[0][0].first, 105 - 25.4f) && near(s[0][1].first, 105 - 50.8f));
    // dot (one point) and repeated points: nothing sent
    a.motion.clear();
    a.run({"G0 X10 Y10", "M3", "G1 X10 Y10", "M5", "M2"});
    assert(a.motion.empty());
}

// longer than HOLD_PTS: goes out in parts, every point once; a stop while points are held leaves nothing behind
static void test_hold_limit_and_stop() {
    App a;
    a.run({"G0 X10 Y40", "M3"});
    int n = MitraGrbl::HOLD_PTS + 500;
    for (int i = 1; i <= n; i++) a.g.Line("G1 X" + std::to_string(10 + (i % 2)) + " Y" + std::to_string(40 + i * 0.01));
    assert(!a.motion.empty());
    a.run({"M5", "M2"});
    auto s = a.strokes();
    assert(s.size() == 1 && (int)s[0].size() == n + 1);
    a.motion.clear();
    a.run({"G0 X10 Y10", "M3", "G1 X20 Y10"});
    a.g.NewJob();
    assert(a.run({"G0 X10 Y10", "M3", "G1 X20 Y10", "M5", "M2"}) == 5);
    assert(a.strokes().size() == 1 && a.strokes()[0].size() == 2);
}

int main() {
    test_hold_limit_and_stop();
    test_job();
    test_long_stroke_pieces();
    test_skip_and_cut();
    test_motion_failure();
    test_misc();
    printf("test_grbl: all passed\n");
}
