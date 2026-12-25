// PC test of the head's planning in mitra_motion.h (text -> protocol v2 lines, dotted mode) and the stop shortcut.
// The ESP-IDF headers it names are replaced by mitra/tests/stubs (nothing runs on hardware).
//   (repo root) g++ -std=c++20 -O1 -Wall -I mitra/tests/stubs -I main/boards/mitra-head mitra/tests/test_plan.cc -o tp && ./tp
//   or in the IDF image: docker run --rm -v <repo>:/h -w /h espressif/idf:release-v6.1 bash -c "g++ ... && ./tp"
//   ./tp lines MITRA 30 [dotted]    prints the lines (compare with MitraByj head/tools/plan_text.py: same output)
#include "mitra_motion.h"

#include <cassert>
#include <cstdio>
#include <cstring>

static int dots_in(const std::vector<std::string>& lines) {
    int n = 0;
    for (auto& l : lines) {
        assert(l.rfind("DOTS ", 0) == 0);
        int v = 0;
        for (size_t i = 4; i < l.size(); i++)
            if (l[i] == ' ') v++;
        assert(v % 2 == 0 && v / 2 >= 1 && v / 2 <= MitraMotion::MAX_PTS);
        n += v / 2;
    }
    return n;
}

int main(int argc, char** argv) {
    if (argc >= 4 && !strcmp(argv[1], "lines")) {
        std::vector<std::string> out;
        std::string err;
        bool ok = MitraMotion::PlanText(argv[2], atof(argv[3]), out, err, argc > 4 && !strcmp(argv[4], "dotted"));
        if (!ok) { printf("ERR %s\n", err.c_str()); return 1; }
        for (auto& l : out) printf("%s\n", l.c_str());
        return 0;
    }
    // dotted: only DOTS lines, <= 16 points each, all in the zone, spacing ~DotMm
    std::vector<std::string> solid, dotted;
    std::string err;
    assert(MitraMotion::PlanText("RAVI", 30, solid, err));
    assert(MitraMotion::PlanText("RAVI", 30, dotted, err, true));
    int nd = dots_in(dotted);
    assert(nd > 40 && nd < 120);
    for (auto& l : solid) assert(l.rfind("STROKE ", 0) == 0 || l.rfind("CONT ", 0) == 0);
    // a closed letter (O): no dot on top of another where the stroke runs over its start
    std::vector<std::string> o;
    assert(MitraMotion::PlanText("O", 30, o, err, true));
    std::vector<float> xy;
    for (auto& l : o) {
        const char* p = l.c_str() + 4;
        char* e;
        while (true) {
            float v = strtof(p, &e);
            if (e == p) break;
            xy.push_back(v);
            p = e;
        }
    }
    for (size_t i = 0; i < xy.size(); i += 2)
        for (size_t j = i + 2; j < xy.size(); j += 2)
            assert(std::hypot(xy[i] - xy[j], xy[i + 1] - xy[j + 1]) >= 0.5f * MitraMotion::DotMm(30) - 0.11f);
    // too wide for the paper still fails in dotted mode
    std::vector<std::string> big;
    assert(!MitraMotion::PlanText("MITRAMITRA", 60, big, err, true));
    // write_text at a clean place (x, y = the text's centre, 2026-12-25): the same lines, moved by (x - CX, y - CY)
    std::vector<std::string> mid, moved;
    assert(MitraMotion::PlanText("A", 30, mid, err) && MitraMotion::PlanText("A", 30, moved, err, false, 50, 200));
    assert(mid.size() == moved.size());
    float ax, ay, bx, by;
    assert(sscanf(mid[0].c_str(), "STROKE %f %f", &ax, &ay) == 2 && sscanf(moved[0].c_str(), "STROKE %f %f", &bx, &by) == 2);
    assert(std::fabs(bx - ax - (50 - MitraMotion::CX)) < 0.11f && std::fabs(by - ay - (200 - MitraMotion::CY)) < 0.11f);
    // ... and a place where the text would leave the paper is refused
    assert(!MitraMotion::PlanText("A", 30, moved, err, false, 100, 200));

    // the stop shortcut (what the child said -> stop at once)
    const char* yes[] = {"Stop.", "Stop!", "Hey Kira, stop.", "Hekira stop it", "Mitra, stop please.", "Stop, stop, stop!",
                         "No, stop!", "Okay stop drawing.", "Stopped.", "Can you stop?"};
    const char* no[] = {"Don't stop.", "Stop drawing the sun and draw a cat.", "What is a bus stop?", "Hey Kira, draw a star.",
                        "", "Hey Kira."};
    for (auto s : yes) assert(MitraMotion::IsStopCommand(s));
    for (auto s : no) assert(!MitraMotion::IsStopCommand(s));

    // server drawing in parts (lines kept in PSRAM on the head, handed to the job without a second copy)
    MitraMotion& m = MitraMotion::Get();          // no Start(): no link task, the job just waits
    size_t n = 0;
    assert(m.Queue("STROKE 1 200 2 201\r\nCONT 3 202 \n\n", true, false, "a test", &n) == "" && n == 2);
    assert(m.Queue("bogus 1 2", false, false, "a test", &n).rfind("not a drawing line", 0) == 0);
    assert(m.Queue("DOTS 1 200 5 200\n", true, false, "a test", &n) == "" && n == 1);    // a bad part dropped the rest
    assert(m.Queue("PEN UP\nPARK", false, true, "a test", &n) == "" && n == 3 && m.Busy());
    assert(m.Queue("STROKE 1 200 2 201", true, true, "b", &n).rfind("busy", 0) == 0);

    printf("plan: RAVI 30 mm solid %zu lines, dotted %zu lines / %d dots; O dotted without doubles; stop shortcut %zu + %zu "
           "cases: all passed\n", solid.size(), dotted.size(), nd, sizeof(yes) / sizeof(*yes), sizeof(no) / sizeof(*no));
    return 0;
}
