// Test for the loading screen redraw throttle rule (src/modules/loadbar_core.h).
#include <stdio.h>

#include "../src/modules/loadbar_core.h"

using loadbar::shouldDraw;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

int main() {
    printf("test_loadbar\n");
    check("first call draws", shouldDraw(0.01f, 1000, 0, 50));
    check("within the interval: skipped", !shouldDraw(0.2f, 1030, 1000, 50));
    check("interval reached: draws", shouldDraw(0.2f, 1050, 1000, 50) && shouldDraw(0.3f, 2000, 1000, 50));
    check("the end always draws", shouldDraw(1.0f, 1001, 1000, 50) && shouldDraw(1.5f, 1001, 1000, 50));
    // 177 files 15 ms apart: about one draw in four (50 ms / 15 ms), plus the end.
    int drawn = 0;
    int64_t last = 0;
    for (int i = 1; i <= 177; i++) {
        float f = (float)i / 177.0f;
        int64_t now = 1000 + i * 15;
        if (shouldDraw(f, now, last, 50)) drawn++, last = f >= 1.0f ? 0 : now;
    }
    check("177 files 15 ms apart: about a quarter drawn", drawn >= 44 && drawn <= 47);
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
