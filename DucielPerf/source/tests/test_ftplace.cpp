// ft_projcache (ftplace_core.h): placeFast must give the client's result bit
// for bit; it is compared with placeReference, a literal port of the client's
// search (0x5097A0: FIFO, 4 layer scans per pop, no visited set), on random
// layouts built like the game's (numbers stacked over a pack of mobs).
// ft_merge (ftmerge_core.h): grouping, threshold, anchor and text.
#define FTPLACE_REFERENCE
#include "../src/modules/ftmerge_core.h"
#include "../src/modules/ftplace_core.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

using ftplace::Rect;

// The client's 0x8087E0 (9 rows of 4 directions), build 5875.
static const int32_t k_order[36] = {0, 2, 3, 1, 1, 0, 2, 0, 1, 3, 2, 3, 0, 1, 3, 1, 0, 2,
                                    3, 2, 0, 1, 0, 1, 0, 2, 0, 2, 3, 1, 3, 1, 3, 2, 3, 2};

// Screen like 0x509BF0's: x in [0, 0.8], y in [0, 0.6 - 0.0375] (flags when a side crosses an edge).
static uint32_t offscreen(const Rect &r, void *) {
    uint32_t f = 0;
    if (r.l < 0.0f) f |= 1;
    if (r.r > 0.8f) f |= 2;
    if (r.b < 0.0f) f |= 8;
    if (r.t > 0.5625f) f |= 4;
    return f;
}
// 0x509DD0: (W / width + 1) * (H / height + 1).
static uint32_t maxIter(const Rect &r) {
    return (uint32_t)((int)(0.8f / (r.r - r.l)) + 1) * (uint32_t)((int)(0.6f / (r.t - r.b)) + 1);
}

static uint32_t g_rng = 12345;
static float frand() {
    g_rng = g_rng * 1664525u + 1013904223u;
    return (float)(g_rng >> 8) / 16777216.0f;
}

static Rect numberRect(float x, float y, float hw, float hh) { return Rect{y + hh, x - hw, y - hh, x + hw}; }

static ftplace::Work g_work;

int main() {
    printf("Placer primitives:\n");
    {
        Rect s{0.3f, 0.1f, 0.2f, 0.2f}, q{0.25f, 0.15f, 0.15f, 0.25f};
        check("overlap found", ftplace::firstOverlap(&s, 1, q) == 0);
        Rect touching{0.4f, 0.1f, 0.3f, 0.2f}; // q.b == s.t: no overlap (strict)
        check("edges touching: no overlap", ftplace::firstOverlap(&s, 1, touching) == -1);
        Rect up = ftplace::shift(q, s, 0), down = ftplace::shift(q, s, 3);
        check("up: bottom on the other's top", up.b == s.t && up.l == q.l && up.r == q.r);
        check("down: top on the other's bottom", down.t == s.b && down.l == q.l);
        Rect left = ftplace::shift(q, s, 1), right = ftplace::shift(q, s, 2);
        check("left: moved by q.r - s.l", left.r == q.r - (q.r - s.l) && left.l == q.l - (q.r - s.l) && left.t == q.t);
        check("right: left edge on the other's right", right.l == s.r);
        Rect nan{NAN, 0.15f, 0.15f, 0.25f};
        check("NaN counts as overlapping (unordered compares)", ftplace::firstOverlap(&s, 1, nan) == 0);
        float out[2];
        uint32_t moved;
        ftplace::placeOutput(up, q, out, &moved);
        check("output: centre x, top y, moved", out[0] == (up.r + up.l) * 0.5f && out[1] == up.t && moved == 1);
        ftplace::placeOutput(q, q, out, &moved);
        check("output: not moved", moved == 0);
    }

    printf("placeFast vs the client's loop (random packs):\n");
    {
        static Rect layer[400];
        int cases = 0, found = 0, gave_up = 0, diff = 0, too_big = 0;
        uint64_t pops = 0, scans = 0;
        double t_fast = 0, t_ref = 0;
        LARGE_INTEGER f, a, b, c;
        QueryPerformanceFrequency(&f);
        for (int round = 0; round < 600; round++) {
            // A pack: mobs around one point, numbers over each, more of them each frame.
            int n = 1 + (int)(frand() * (round % 3 == 0 ? 200 : 60));
            float cx = 0.1f + frand() * 0.6f, cy = 0.1f + frand() * 0.4f, spread = 0.005f + frand() * 0.15f;
            float hw = 0.01f + frand() * 0.02f, hh = 0.008f + frand() * 0.006f;
            uint32_t count = 0;
            for (int i = 0; i < n; i++) {
                // Several numbers of one unit start at the same point (exact duplicates).
                float x = cx + (frand() - 0.5f) * spread, y = cy + (frand() - 0.5f) * spread;
                int same = 1 + (int)(frand() * 3);
                for (int k = 0; k < same && count < 400; k++) {
                    Rect q = numberRect(x, y + k * 0.001f * (round & 1), hw, hh);
                    Rect root = q;
                    uint32_t fl = offscreen(q, nullptr);
                    if (fl) { // what the client's clamp does, roughly: keep it on screen
                        float dx = q.l < 0 ? -q.l : q.r > 0.8f ? 0.8f - q.r : 0;
                        float dy = q.b < 0 ? -q.b : q.t > 0.5625f ? 0.5625f - q.t : 0;
                        root = Rect{q.t + dy, q.l + dx, q.b + dy, q.r + dx};
                    }
                    int start = (int)(frand() * 9);
                    ftplace::Env e{layer, count, k_order + start * 4, &offscreen, nullptr};
                    uint32_t mi = maxIter(q);
                    Rect r1, r2;
                    QueryPerformanceCounter(&a);
                    ftplace::Status s1 = ftplace::placeFast(g_work, e, q, root, mi, r1);
                    QueryPerformanceCounter(&b);
                    ftplace::Status s2 = ftplace::placeReference(e, q, root, mi, r2);
                    QueryPerformanceCounter(&c);
                    t_fast += (double)(b.QuadPart - a.QuadPart) / f.QuadPart;
                    t_ref += (double)(c.QuadPart - b.QuadPart) / f.QuadPart;
                    cases++;
                    if (s1 == ftplace::TOO_BIG) {
                        too_big++;
                    } else {
                        if (s1 != s2 || !ftplace::sameBits(r1, r2)) {
                            if (diff < 5)
                                printf("    differs: case %d, %u rects, status %d/%d\n", cases, count, s1, s2);
                            diff++;
                        }
                        (s1 == ftplace::FOUND ? found : gave_up)++;
                        pops += g_work.pops;
                        scans += g_work.scans;
                    }
                    float o[2];
                    uint32_t m;
                    ftplace::placeOutput(s2 == ftplace::FOUND ? r2 : q, q, o, &m);
                    layer[count++] = s2 == ftplace::FOUND ? r2 : q; // placed numbers join the layer
                }
            }
        }
        printf("    %d placements: %d found, %d gave up, %d too big; %.1f pops and %.1f scans per placement\n",
               cases, found, gave_up, too_big, (double)pops / cases, (double)scans / cases);
        printf("    time per placement: ours %.2f us, client's loop %.2f us (x%.1f)\n", t_fast * 1e6 / cases,
               t_ref * 1e6 / cases, t_ref / (t_fast > 0 ? t_fast : 1));
        check("same status and same bits in every case", diff == 0);
        check("searches that give up are covered", gave_up > 0);
        check("no search too big for our memory", too_big == 0);
    }

    printf("Edge cases:\n");
    {
        Rect s{0.3f, 0.1f, 0.2f, 0.2f}, q{0.25f, 0.15f, 0.15f, 0.25f}, r1, r2;
        ftplace::Env e{&s, 1, k_order, &offscreen, nullptr};
        check("maxIter 0: gives up at once, returns the original",
              ftplace::placeFast(g_work, e, q, q, 0, r1) == ftplace::GAVE_UP && ftplace::sameBits(r1, q));
        int32_t none[4] = {-1, -1, -1, -1};
        ftplace::Env e2{&s, 1, none, &offscreen, nullptr};
        check("no direction: queue empties, original back",
              ftplace::placeFast(g_work, e2, q, q, 100, r1) == ftplace::GAVE_UP &&
                  ftplace::placeReference(e2, q, q, 100, r2) == ftplace::GAVE_UP && ftplace::sameBits(r1, r2));
        Rect free_q{0.5f, 0.5f, 0.45f, 0.55f};
        check("empty layer: the rect itself",
              ftplace::placeFast(g_work, ftplace::Env{&s, 0, k_order, &offscreen, nullptr}, free_q, free_q, 10, r1) ==
                      ftplace::FOUND &&
                  ftplace::sameBits(r1, free_q));
        check("maxIter above our limit: TOO_BIG (the client's code runs)",
              ftplace::placeFast(g_work, e, q, q, ftplace::MAX_ITER + 1, r1) == ftplace::TOO_BIG);
    }

    printf("ft_merge:\n");
    {
        static ftmerge::State st{}; // large (shown[]): not on the stack
        ftmerge::Key volley{0x1000, 0xC4D8A0, 0, 0}, crit{0x1000, 0xC4D8A0, 2, 0}, dot{0x1000, 0xC4D8A0, 0, 1};
        int shown = 0, merged = 0, first = 0, first_at = -1;
        for (int i = 0; i < 102; i++) {
            ftmerge::Group &g = ftmerge::groupFor(st, volley, 1000 + i / 40); // 102 hits in 3 ms
            ftmerge::Action a = ftmerge::hit(g, 10, 0x5000 + i * 0x40, i == 57, 94);
            if (a == ftmerge::SHOW) {
                shown++;
                ftmerge::recordShown(g, 0x70000 + i * 0x80, 0x5000 + i * 0x40, 1000 + i / 40);
            } else {
                merged++;
                if (a == ftmerge::MERGE_FIRST) first++, first_at = i;
            }
        }
        ftmerge::Group &g = ftmerge::groupFor(st, volley, 1003);
        check("threshold 10: 10 shown, 92 merged", shown == 10 && merged == 92);
        check("MERGE_FIRST once, at the 11th hit", first == 1 && first_at == 10);
        check("the 10 shown numbers are recorded for removal", g.nshown == 10 && g.shown[0].number == 0x70000 &&
                                                                 g.shown[9].unit == 0x5000 + 9 * 0x40);
        check("sum and count of all hits", g.count == 102 && g.sum == 9588);
        char t[0x40];
        ftmerge::text(t, g);
        check("text \"9588 (102 hits)\"", strcmp(t, "9588 (102 hits)") == 0);
        check("anchor: the target (hit 57)", ftmerge::anchorUnit(g) == 0x5000 + 57 * 0x40);
        ftmerge::Group &c = ftmerge::groupFor(st, crit, 1003);
        check("crits: their own group", &c != &g && c.count == 0);
        ftmerge::Group &d = ftmerge::groupFor(st, dot, 1003);
        check("periodic: its own group", &d != &g && &d != &c);
        ftmerge::Group &later = ftmerge::groupFor(st, volley, 1000 + ftmerge::WINDOW_MS + 1);
        check("after the window: a new group", later.count == 0 && later.start == 1000 + ftmerge::WINDOW_MS + 1);
        ftmerge::hit(later, 10, 0x9000, false, 5);
        check("no target hit: anchor = first unit", ftmerge::anchorUnit(later) == 0x9000);
        check("threshold 0: always shown", ftmerge::hit(later, 0, 0x9000, false, 5) == ftmerge::SHOW);
        {
            ftmerge::Group &one = ftmerge::groupFor(st, ftmerge::Key{0x2000, 0, 0, 0}, 1003);
            check("threshold 1: the 1st hit shown", ftmerge::hit(one, 1, 0x9100, false, 7) == ftmerge::SHOW);
            ftmerge::recordShown(one, 0x71000, 0x9100, 1003);
            check("threshold 1: the 2nd hit merges all (2 hits)",
                  ftmerge::hit(one, 1, 0x9140, false, 8) == ftmerge::MERGE_FIRST && one.count == 2 && one.sum == 15 &&
                      one.nshown == 1);
            check("threshold 1: the 3rd hit updates", ftmerge::hit(one, 1, 0x9180, false, 9) == ftmerge::MERGE);
            ftmerge::Group &again = ftmerge::groupFor(st, ftmerge::Key{0x2000, 0, 0, 0}, 1003 + ftmerge::WINDOW_MS + 1);
            check("a new group (reused entry) starts with nothing recorded", again.nshown == 0 && again.count == 0);
            for (int i = 0; i < ftmerge::MAX_SHOWN + 5; i++) ftmerge::recordShown(again, 0x80000 + i, 0x9100, 1);
            ftmerge::recordShown(again, 0, 0x9100, 1);
            check("recorded numbers capped at MAX_SHOWN", again.nshown == (uint32_t)ftmerge::MAX_SHOWN);
        }
        static ftmerge::Group big{};
        big.sum = 9223372036854775807LL;
        big.count = 4000000000u;
        ftmerge::text(t, big);
        check("longest text fits the number's 0x40 bytes", strlen(t) < 0x40);
        static ftmerge::State full{};
        for (int i = 0; i < ftmerge::MAX_GROUPS; i++)
            ftmerge::groupFor(full, ftmerge::Key{(uint32_t)i + 1, 0, 0, 0}, 500 + i);
        ftmerge::Group &n = ftmerge::groupFor(full, ftmerge::Key{999, 0, 0, 0}, 520);
        check("all groups open: the oldest is reused", &n == &full.g[0] && n.key.spell == 999);
        check("threshold clamped", ftmerge::clampThreshold(-5) == 0 && ftmerge::clampThreshold(5000) == 1000);
    }

    printf("%s\n", g_failures ? "FAIL" : "PASS");
    return g_failures ? 1 : 0;
}
