// The facing a unit shows (0.9.29), shared by models.cpp and tests/test_facing.cpp.
//
// The movement facing (movement + 0x1C, what the client's facing getter
// 0x5F1F30 returns) only changes when the unit moves or turns through movement
// updates. An NPC standing still turns to face its target on the client side
// only: in game (/dperf facing) the movement facing stayed at 1.57 rad while a
// mob turned toward a player walking around it (125, 235, 301, 357 degrees).
// So for an NPC that is not moving and has a target (another unit the client
// knows, not on top of it), the facing shown is the direction toward that
// target. Players, moving NPCs and NPCs without a target keep the movement
// facing.
#pragma once

#include <math.h>
#include <stdint.h>

namespace facing {

constexpr float TWO_PI = 6.28318531f;
constexpr uint32_t MOVING_MS = 300; // moved within this long: still moving
constexpr float MOVED_YARDS = 0.05f;

inline float normalize(float a) {
    a = fmodf(a, TWO_PI);
    return a < 0 ? a + TWO_PI : a;
}

// move_facing: movement facing. has_target: the unit's target is another unit
// the client knows, at (tx, ty).
inline float shown(bool npc, bool moving, bool has_target, float x, float y, float tx, float ty, float move_facing) {
    if (!npc || moving || !has_target) return move_facing;
    float dx = tx - x, dy = ty - y;
    if (dx * dx + dy * dy < 0.0001f) return move_facing;
    return normalize(atan2f(dy, dx));
}

// Recently moved units, by GUID (a few dozen at once at most: attached
// models' units and the ones addons ask about).
struct MoveTracker {
    static constexpr int N = 64;
    struct Entry {
        uint64_t guid;
        float x, y;
        uint32_t moved_at, seen_at;
    } e[N] = {};

    // true while the unit moved within MOVING_MS. A unit seen for the first time
    // counts as not moving.
    bool moving(uint64_t guid, float x, float y, uint32_t now) {
        Entry *slot = nullptr, *oldest = &e[0];
        for (Entry &x0 : e) {
            if (x0.guid == guid) {
                slot = &x0;
                break;
            }
            if ((int32_t)(x0.seen_at - oldest->seen_at) < 0) oldest = &x0;
        }
        if (!slot) {
            *oldest = Entry{guid, x, y, now - MOVING_MS - 1, now};
            return false;
        }
        slot->seen_at = now;
        if (fabsf(x - slot->x) + fabsf(y - slot->y) > MOVED_YARDS) {
            slot->x = x, slot->y = y;
            slot->moved_at = now;
        }
        return now - slot->moved_at <= MOVING_MS;
    }
};

} // namespace facing
