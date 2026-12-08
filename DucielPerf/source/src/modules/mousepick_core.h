// World mouse pick reuse (0.9.65, setting mousepick_ms; pure logic, tested by
// tests/test_mousepick.cpp). Used by perf_mousepick.cpp; docs/bench-spikes.md.
//
// Every frame the cursor is over the 3D world, CGWorldFrame::OnLayerUpdate
// (0x481790) asks 0x481190 what is under it: a ray from the camera through the
// cursor cast against terrain, WMOs and models (0x480DF0). 0.8 ms of a 13 ms
// raid frame. With mousepick_ms > 0 that per-frame call (only it: 0x48184A)
// gives the previous answer again while
//   - the cursor is where it was (same x, y passed in),
//   - no mouse button is down,
//   - the previous pick is younger than mousepick_ms,
//   - the object it found (if any) still exists,
// and picks for real otherwise. What the caller does with the answer (cursor
// shape, mouseover unit, ground targeting) then runs as usual.
#pragma once

#include <stdint.h>
#include <string.h>

namespace mousepick {

constexpr int OUT_BYTES = 0x30; // the caller's result struct (0x481790: ebp-0x38, 12 dwords zeroed)

struct Cache {
    bool have;
    uint32_t frame;       // the CGWorldFrame
    uint32_t x, y;        // the cursor as passed (float bits)
    int64_t at_ms;
    uint32_t result;      // 1: ground / no object, 2: an object (its GUID first in out)
    uint8_t out[OUT_BYTES];
};

inline uint64_t resultGuid(const Cache &c) {
    uint64_t g;
    memcpy(&g, c.out, 8);
    return c.result >= 2 ? g : 0;
}

// Every rule but the mouse buttons and the object: same world frame and cursor, a young
// enough pick. Only then can reuse() say yes, so the caller reads the buttons (three
// GetAsyncKeyState) and looks the object up only then (1.0).
inline bool candidate(const Cache &c, uint32_t frame, uint32_t x, uint32_t y, int64_t now_ms, int interval_ms) {
    if (interval_ms <= 0 || !c.have) return false;
    if (c.frame != frame || c.x != x || c.y != y) return false;
    return !(now_ms - c.at_ms >= interval_ms || now_ms < c.at_ms);
}

// Can the cached pick answer this call?
inline bool reuse(const Cache &c, uint32_t frame, uint32_t x, uint32_t y, int64_t now_ms, int interval_ms,
                  bool button_down, bool object_exists) {
    if (button_down || !candidate(c, frame, x, y, now_ms, interval_ms)) return false;
    if (c.result >= 2 && !object_exists) return false;
    return true;
}

inline void store(Cache &c, uint32_t frame, uint32_t x, uint32_t y, int64_t now_ms, uint32_t result,
                  const uint8_t *out) {
    c.have = true;
    c.frame = frame, c.x = x, c.y = y, c.at_ms = now_ms, c.result = result;
    memcpy(c.out, out, OUT_BYTES);
}

} // namespace mousepick
