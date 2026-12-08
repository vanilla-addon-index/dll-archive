// Test for the Lua GC fixes (src/modules/luagc_core.h): luagc::sweepList against
// transcriptions of the client's sweeplist (Lua 5.0.2, 0x6F7210) and of
// Lua 5.0.3's, on random object lists (fake memory).
#include <stdio.h>
#include <string.h>

#include <vector>

#include "../src/modules/luagc_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Fake client memory: objects of 8 bytes at 0x1000 + 0x10*i, the anchor at 0x10.
struct Mem {
    std::vector<uint8_t> b = std::vector<uint8_t>(0x20000);
    uint32_t rd32(uint32_t a) {
        uint32_t v;
        memcpy(&v, &b[a], 4);
        return v;
    }
    uint8_t rd8(uint32_t a) { return b[a]; }
    void wr32(uint32_t a, uint32_t v) { memcpy(&b[a], &v, 4); }
    void wr8(uint32_t a, uint8_t v) { b[a] = v; }
};
constexpr uint32_t ANCHOR = 0x10;
inline uint32_t objAt(int i) { return 0x1000 + 0x10 * (uint32_t)i; }

// Reference: 5.0.2 / 5.0.3 sweeplist (lgc.c), freed objects appended to `freed`.
static uint32_t refSweep(Mem &m, int32_t limit, bool v503, std::vector<uint32_t> &freed) {
    uint32_t count = 0, p = ANCHOR, curr;
    while ((curr = m.rd32(p)) != 0) {
        int32_t mk = m.rd8(curr + 5);
        if (v503) mk &= ~0x06;
        if (mk > limit) {
            m.wr8(curr + 5, m.rd8(curr + 5) & 0xFE);
            p = curr;
        } else {
            count++;
            m.wr32(p, m.rd32(curr));
            freed.push_back(curr);
        }
    }
    return count;
}

static uint32_t g_seed = 7;
static uint32_t rnd(uint32_t n) {
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 16) % n;
}

// A random list: n objects in random order, random mark bytes.
static void build(Mem &m, int n, bool weak) {
    std::vector<int> order(n);
    for (int i = 0; i < n; i++) order[i] = i;
    for (int i = n - 1; i > 0; i--) {
        int j = (int)rnd((uint32_t)i + 1), t = order[i];
        order[i] = order[j], order[j] = t;
    }
    uint32_t p = ANCHOR;
    for (int k = 0; k < n; k++) {
        uint32_t o = objAt(order[k]);
        m.wr32(p, o);
        m.wr32(o, 0);
        uint8_t mk = (uint8_t)(rnd(2) | (rnd(8) == 0 ? 0x10 : 0)); // reachable / fixed
        if (weak) mk |= (uint8_t)(rnd(4) << 1);                     // weak-mode bits 0x02/0x04
        m.wr8(o + 5, mk);
        p = o;
    }
}

int main() {
    printf("test_luagc\n");
    long runs = 0, same503 = 0, sameNoWeak = 0, zombiesOk = 0;
    for (int it = 0; it < 4000; it++) {
        int n = (int)rnd(200);
        bool weak = it % 2 == 0;
        int32_t limit = it % 7 == 0 ? 0x100 : 0;
        Mem a, b, c;
        build(a, n, weak);
        b = a, c = a;
        std::vector<uint32_t> fa, fb, fc;
        luagc::SweepCount cnt = {};
        uint32_t na = luagc::sweepList(a, ANCHOR, limit, [&](uint32_t o) { fa.push_back(o); }, &cnt);
        uint32_t nb = refSweep(b, limit, true, fb);  // Lua 5.0.3
        uint32_t nc = refSweep(c, limit, false, fc); // the client (5.0.2)
        runs++;
        if (na == nb && fa == fb && a.b == b.b) same503++;
        if (!weak && na == nc && fa == fc && a.b == c.b) sameNoWeak++;
        if (cnt.freed == na && cnt.zombies == na - nc) zombiesOk++;
    }
    printf("    %ld random lists (half with weak-mode bits, 1 in 7 with the close-all limit)\n", runs);
    check("same as Lua 5.0.3's sweeplist: count, free order, memory", same503 == runs);
    check("without weak bits: same as the client's (5.0.2) sweeplist", sameNoWeak == runs / 2);
    check("zombies = objects 5.0.3 frees that 5.0.2 keeps", zombiesOk == runs);

    // A once-weak unreachable table (mark 0x02): 5.0.2 keeps it, the fix frees it.
    {
        Mem m;
        m.wr32(ANCHOR, objAt(0));
        m.wr32(objAt(0), objAt(1));
        m.wr32(objAt(1), 0);
        m.wr8(objAt(0) + 5, 0x02); // weak keys, not reached
        m.wr8(objAt(1) + 5, 0x03); // weak keys, reached
        std::vector<uint32_t> f;
        luagc::SweepCount cnt = {};
        luagc::sweepList(m, ANCHOR, 0, [&](uint32_t o) { f.push_back(o); }, &cnt);
        check("unreached once-weak table freed, counted as a zombie", f.size() == 1 && f[0] == objAt(0) && cnt.zombies == 1);
        check("reached weak table kept, unmarked, weak bits kept", m.rd32(ANCHOR) == objAt(1) && m.rd8(objAt(1) + 5) == 0x02);
    }

    printf(g_failures ? "test_luagc: %d FAILED\n" : "test_luagc: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
