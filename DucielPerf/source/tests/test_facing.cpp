// Test for the shown-facing rule (src/modules/facing_core.h).
#include <math.h>
#include <stdio.h>

#include "../src/modules/facing_core.h"

using namespace facing;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}
static bool near(float a, float b) { return fabsf(a - b) < 0.001f; }

int main() {
    printf("test_facing\n");
    // The in-game case: movement facing stuck at 1.57 while the mob turns toward a player walking around it.
    const float stuck = 1.57f;
    struct { float tx, ty, want; } around[] = {
        {10, 0, 0}, {0, 10, 1.5707963f}, {-10, 0, 3.1415927f}, {0, -10, 4.712389f}, {7, -7, 5.497787f}};
    bool all = true;
    for (auto &c : around) all &= near(shown(true, false, true, 0, 0, c.tx, c.ty, stuck), c.want);
    check("still NPC with a target: faces it, all around (0..2pi)", all);
    check("moving NPC: movement facing", near(shown(true, true, true, 0, 0, 0, -10, stuck), stuck));
    check("NPC without a target: movement facing", near(shown(true, false, false, 0, 0, 0, 0, stuck), stuck));
    check("player: movement facing", near(shown(false, false, true, 0, 0, 0, -10, stuck), stuck));
    check("target on top of it: movement facing", near(shown(true, false, true, 5, 5, 5, 5, stuck), stuck));

    MoveTracker m;
    check("first seen: not moving", !m.moving(1, 0, 0, 1000));
    check("same place: not moving", !m.moving(1, 0, 0, 1100));
    check("moved: moving", m.moving(1, 2, 0, 1200));
    check("stopped, within 300 ms: still moving", m.moving(1, 2, 0, 1400));
    check("stopped for over 300 ms: not moving", !m.moving(1, 2, 0, 1600));
    check("tiny jitter (0.02 yd): not moving", !m.moving(1, 2.02f, 0, 1700));
    check("units kept apart", !m.moving(2, 50, 50, 1700) && m.moving(1, 9, 9, 1800) && !m.moving(2, 50, 50, 1800));
    for (uint64_t g = 100; g < 300; g++) m.moving(g, 0, 0, 2000 + (uint32_t)g); // more units than slots
    check("full table: the oldest slot is reused", !m.moving(5000, 1, 1, 3000));

    printf(g_failures ? "test_facing: %d FAILED\n" : "test_facing: ok\n", g_failures);
    return g_failures ? 1 : 0;
}
