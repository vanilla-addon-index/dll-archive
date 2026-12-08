// Slow periods (0.9.29): long stretches of low FPS, which the freeze watchdog
// (single frames over its threshold) does not see. Shared by framestats.cpp
// and tests/test_slowperiod.cpp.
//
// Frames are summed over windows of WINDOW_MS of game time. A window is
//   slow  when its FPS is under FPS_SLOW and at least half of its frames take
//         over 1000 / FPS_SLOW ms (so one long freeze among fast frames is not
//         a slow period: the watchdog reports those);
//   fine  when its FPS is at least FPS_OK (between the two: no change).
// A window with a frame outside the world (loading screen, login) or with the
// game in the background (its FPS is capped there) does not count either way.
// Events: START (first slow window), STILL (every REPEAT_MS while slow),
// END (first fine window, with the whole period's average).
#pragma once

#include <stdint.h>
#include <string.h>

namespace slowperiod {

constexpr double WINDOW_MS = 10000.0;
constexpr double FPS_SLOW = 20.0, FPS_OK = 30.0;
constexpr double REPEAT_MS = 60000.0;

// Per-frame times summed over a window (ms), when the frame counters are on.
// GPU (0.9.38): GPU time of the frames measured (gpuFrame), results of a few frames back.
enum Part { WORLD_UPDATE, WORLD_RENDER, PRESENT, LUA_ONUPDATE, PACKET, GC, UI_RENDER, GPU, PART_COUNT };
inline const char *const k_part_names[PART_COUNT] = {"world update", "world render", "present (GPU wait)",
                                                     "Lua OnUpdate", "network + events", "GC", "UI render",
                                                     "GPU time"};

struct Window {
    double ms = 0, worst = 0;
    int frames = 0, slow_frames = 0, counted = 0; // counted: frames with the counters on
    double parts[PART_COUNT] = {};
    bool valid = true;
    double fps() const { return ms > 0 ? frames * 1000.0 / ms : 0; }
    double frameMs() const { return frames ? ms / frames : 0; }
    // per-frame average of a part over the counted frames
    double part(int p) const { return counted ? parts[p] / counted : 0; }
};

enum Event { NONE, START, STILL, END };

struct Report {
    Event event = NONE;
    Window w;             // the window just closed (START, STILL) or the period (END)
    double duration_ms = 0; // since the period started (STILL, END)
};

struct Detector {
    Window cur;
    bool slow = false;
    double since = 0, last_report = 0, clock = 0; // ms of game time seen
    Window period;

    static bool isSlow(const Window &w) { return w.fps() < FPS_SLOW && w.slow_frames * 2 >= w.frames; }
    static bool isFine(const Window &w) { return w.fps() >= FPS_OK; }

    // One frame. parts: per-part ms of this frame, or null (counters off).
    // valid: in the world, game in the foreground. Returns true with *out
    // filled when an event happened.
    bool frame(double frame_ms, const double *parts, bool valid, Report *out) {
        clock += frame_ms;
        cur.ms += frame_ms;
        cur.frames++;
        if (frame_ms > cur.worst) cur.worst = frame_ms;
        if (frame_ms > 1000.0 / FPS_SLOW) cur.slow_frames++;
        if (parts) {
            cur.counted++;
            for (int i = 0; i < PART_COUNT; i++) cur.parts[i] += parts[i];
        }
        if (!valid) cur.valid = false;
        if (cur.ms < WINDOW_MS) return false;

        Window w = cur;
        cur = Window();
        if (!w.valid) return false; // loading screen or background: no decision
        if (!slow) {
            if (!isSlow(w)) return false;
            slow = true;
            since = clock - w.ms;
            last_report = clock;
            period = w;
            *out = Report{START, w, w.ms};
            return true;
        }
        if (isFine(w)) { // the period ends with the window before this one
            slow = false;
            *out = Report{END, period, clock - w.ms - since};
            return true;
        }
        add(period, w);
        if (clock - last_report >= REPEAT_MS) {
            last_report = clock;
            *out = Report{STILL, w, clock - since};
            return true;
        }
        return false;
    }

    static void add(Window &a, const Window &b) {
        a.ms += b.ms;
        a.frames += b.frames;
        a.slow_frames += b.slow_frames;
        a.counted += b.counted;
        if (b.worst > a.worst) a.worst = b.worst;
        for (int i = 0; i < PART_COUNT; i++) a.parts[i] += b.parts[i];
    }
};

} // namespace slowperiod
