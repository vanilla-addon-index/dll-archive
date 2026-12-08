// Test for the world mouse pick reuse rule (src/modules/mousepick_core.h).
#include <stdio.h>

#include "../src/modules/mousepick_core.h"

using namespace mousepick;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

int main() {
    printf("test_mousepick\n");
    Cache c;
    memset(&c, 0, sizeof c);
    check("nothing cached: pick", !reuse(c, 1, 10, 20, 100, 50, false, true));
    uint8_t out[OUT_BYTES];
    for (int i = 0; i < OUT_BYTES; i++) out[i] = (uint8_t)i;
    store(c, 1, 10, 20, 100, 1, out);
    check("stored: result and bytes", c.have && c.result == 1 && memcmp(c.out, out, OUT_BYTES) == 0);
    check("same cursor, young: reused", reuse(c, 1, 10, 20, 149, 50, false, true));
    check("as old as the interval: pick", !reuse(c, 1, 10, 20, 150, 50, false, true));
    check("cursor moved: pick", !reuse(c, 1, 11, 20, 110, 50, false, true) && !reuse(c, 1, 10, 21, 110, 50, false, true));
    check("another world frame: pick", !reuse(c, 2, 10, 20, 110, 50, false, true));
    check("mouse button down: pick", !reuse(c, 1, 10, 20, 110, 50, true, true));
    check("off (0 ms): pick", !reuse(c, 1, 10, 20, 110, 0, false, true));
    check("clock went back: pick", !reuse(c, 1, 10, 20, 90, 50, false, true));
    check("ground hit: no GUID", resultGuid(c) == 0);
    uint64_t g = 0xF1300093014949A4ull;
    memcpy(out, &g, 8);
    store(c, 1, 10, 20, 200, 2, out);
    check("object hit: its GUID", resultGuid(c) == g);
    check("object hit, object still there: reused", reuse(c, 1, 10, 20, 210, 50, false, true));
    check("object hit, object gone: pick", !reuse(c, 1, 10, 20, 210, 50, false, false));
    {   // 1.0: candidate() holds every rule but the buttons and the object: the caller reads
        // those only when it is true. reuse() == candidate && !button && (ground || exists),
        // against the 0.9.65 rule, over every combination below.
        auto old = [](const Cache &k, uint32_t f, uint32_t x, uint32_t y, int64_t now, int iv, bool b, bool e) {
            if (iv <= 0 || !k.have || b) return false;
            if (k.frame != f || k.x != x || k.y != y) return false;
            if (now - k.at_ms >= iv || now < k.at_ms) return false;
            if (k.result >= 2 && !e) return false;
            return true;
        };
        static const int64_t k_nows[] = {190, 200, 210, 249, 250, 300};
        static const int k_ivs[] = {0, 50};
        bool same = true, gate = true;
        for (int have = 0; have < 2; have++)
            for (uint32_t res = 1; res <= 2; res++)
                for (uint32_t f = 1; f <= 2; f++)
                    for (uint32_t x = 10; x <= 11; x++)
                        for (int64_t now : k_nows)
                            for (int iv : k_ivs)
                                for (int b = 0; b < 2; b++)
                                    for (int e = 0; e < 2; e++) {
                                        Cache k = c;
                                        k.have = have != 0, k.result = res;
                                        bool r = reuse(k, f, x, 20, now, iv, b != 0, e != 0);
                                        if (r != old(k, f, x, 20, now, iv, b != 0, e != 0)) same = false;
                                        if (r && !candidate(k, f, x, 20, now, iv)) gate = false;
                                    }
        check("reuse: same answers as before (every combination)", same);
        check("reuse: never true without candidate()", gate);
    }
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
