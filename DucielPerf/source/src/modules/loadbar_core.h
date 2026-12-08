// Loading screen redraw throttle (0.9.52, setting loadbar; pure logic, tested
// by tests/test_loadbar.cpp). Used by perf_loadbar.cpp.
//
// While the UI loads, the client's TOC loader (0x6EDB90) calls the progress
// callback 0x407FD0 after every file; when the fraction changed, it redraws
// the whole loading screen and presents it (0x406900 -> 0x58A970, device
// vtable +0x6C). With vsync each present waits for the next refresh: 13-19 ms
// per file, 177 files for one addon = 3.3 s (measured 2026-11-23). A redraw
// is now let through at most every `interval` ticks, and always for the
// first call and the end (fraction >= 1).
#pragma once

#include <stdint.h>

namespace loadbar {

inline bool shouldDraw(float fraction, int64_t now, int64_t last, int64_t interval) {
    return last == 0 || fraction >= 1.0f || now - last >= interval;
}

} // namespace loadbar
