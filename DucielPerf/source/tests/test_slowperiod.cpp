// Test for the slow-period detector (src/modules/slowperiod_core.h).
#include <stdio.h>

#include <vector>

#include "../src/modules/slowperiod_core.h"

using namespace slowperiod;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Feeds `seconds` of frames of `ms` each; returns the events.
static std::vector<Report> run(Detector &d, double seconds, double ms, bool valid = true, const double *parts = nullptr) {
    std::vector<Report> out;
    for (double t = 0; t < seconds * 1000.0; t += ms) {
        Report r;
        if (d.frame(ms, parts, valid, &r)) out.push_back(r);
    }
    return out;
}

int main() {
    printf("test_slowperiod\n");
    {
        Detector d;
        check("60 s at 60 fps: nothing", run(d, 60, 16.7).empty());
        auto e = run(d, 20, 110); // 9 fps (the first window may still hold fast frames)
        check("20 s at 9 fps: START", e.size() == 1 && e[0].event == START);
        check("START: fps and frame time", e.size() == 1 && e[0].w.fps() > 8.9 && e[0].w.fps() < 9.2 &&
                                               e[0].w.frameMs() > 109 && e[0].w.frameMs() < 111);
        e = run(d, 60, 110);
        check("a minute more: one STILL", e.size() == 1 && e[0].event == STILL && e[0].duration_ms > 60000);
        e = run(d, 20, 16.7);
        check("back to 60 fps: END", e.size() == 1 && e[0].event == END);
        check("END: period of 70-90 s at ~9 fps, the fast window left out",
              e.size() == 1 && e[0].duration_ms > 70000 && e[0].duration_ms < 92000 && e[0].w.fps() < 9.5);
        check("then fine: nothing", run(d, 60, 16.7).empty());
    }
    {
        Detector d;
        // One 5 s freeze among fast frames: the watchdog's business.
        std::vector<Report> e;
        Report r;
        if (d.frame(5000, nullptr, true, &r)) e.push_back(r);
        auto f = run(d, 20, 16.7);
        check("one long freeze among fast frames: no slow period", e.empty() && f.empty());
    }
    {
        Detector d;
        check("loading screen / background at 5 fps: nothing", run(d, 60, 200, false).empty());
        check("between 20 and 30 fps: never starts", run(d, 60, 40).empty());
        run(d, 20, 100);
        bool started = d.slow;
        run(d, 30, 40);
        check("between 20 and 30 fps while slow: does not end", started && d.slow);
    }
    {
        Detector d;
        double parts[PART_COUNT] = {60, 70, 55, 3, 1, 0, 75};
        auto e = run(d, 10, 120, true, parts);
        check("counters: per-frame parts averaged",
              e.size() == 1 && e[0].w.counted == e[0].w.frames && e[0].w.part(WORLD_UPDATE) == 60 &&
                  e[0].w.part(PRESENT) == 55);
        Detector n;
        auto e2 = run(n, 10, 120);
        check("counters off: no parts", e2.size() == 1 && e2[0].w.counted == 0 && e2[0].w.part(PRESENT) == 0);
    }
    printf(g_failures ? "test_slowperiod: %d FAILED\n" : "test_slowperiod: ok\n", g_failures);
    return g_failures ? 1 : 0;
}
