// Slow periods (0.9.29): see slowperiod.cpp.
#pragma once

#include <stdint.h>

namespace slowperiod {
// Main thread, every frame (framestats' frame end). parts: this frame's
// slowperiod::Part times in ms, or null when the frame counters are off.
void onFrame(double frame_ms, const double *parts, bool in_world);
} // namespace slowperiod
