// Test for the layout queue fix (src/modules/uilayout_core.h), shared by
// ducielperf.dll (perf_layoutqueue.cpp) and uilayoutfix.dll: both detours are
// queueFast() plus the client fallback, which world B runs here.
//
// Two identical worlds of fake CLayoutFrames (client offsets: 9 points at
// +4, dependents list at +0x30/+0x34, retry byte +0x38, pending link at
// +0x6C) with CFramePoints whose vtable slot 3 is GetRelativeTo. The same
// random operations run on both: SetPoint / ClearPoint (dependents kept like
// the client's AddDependent / RemoveDependent, plus stale dependents entries
// the fast path must ignore), queueing (world A: literal port of 0x7681B0,
// world B: the fast search, falling back to the port like the DLL does) and
// resize passes (like 0x768ED0: the head's dependents are queued, then the
// head leaves the list). After every operation both pending lists must hold
// the same frames in the same order with the same retry counters.
// Then: the byte check on a fake copy, and a timing of both on a nameplate-
// like pass (106 plates, 15 frames each).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <chrono>
#include <random>
#include <vector>

#include "../src/modules/uilayout_bytes.h"
#include "../src/modules/uilayout_core.h"
#include "../src/modules/uilayout_guard.h"

using namespace uilayout;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

constexpr uint32_t LINK_OFF = 0x6C, FRAME_SIZE = 0x80, POINT_SIZE = 0x14, DEP_SIZE = 0x10;

static uint32_t __fastcall getRel(uint32_t point, int) { return m32(point + 0xC); }
static uint32_t __fastcall dummySlot(uint32_t, int) { return 0; }
static uint32_t g_point_vtbl[4] = {(uint32_t)(uintptr_t)&dummySlot, (uint32_t)(uintptr_t)&dummySlot,
                                   (uint32_t)(uintptr_t)&dummySlot, (uint32_t)(uintptr_t)&getRel};

static uint32_t alloc(uint32_t size) { return (uint32_t)(uintptr_t)calloc(1, size); }

struct World {
    uint32_t linkOffset = LINK_OFF;
    uint32_t sentinel;
    Globals g;
    std::vector<uint32_t> frames;
    bool fast;
    uint64_t paths[4] = {};

    World(int n, bool fast_) : fast(fast_) {
        sentinel = alloc(8);
        m32(sentinel) = sentinel;
        m32(sentinel + 4) = sentinel | 1;
        g = {&linkOffset, sentinel};
        for (int i = 0; i < n; i++) {
            uint32_t f = alloc(FRAME_SIZE);
            m32(f + 0x30) = f + 0x30; // dependents list: empty
            m32(f + 0x34) = (f + 0x30) | 1;
            m32(f + 0x78) = (uint32_t)i;
            frames.push_back(f);
        }
    }
    int index(uint32_t f) const { return (int)m32(f + 0x78); } // test-only field
    // AddDependent (0x767EE0): OR the mask into an existing entry or append one.
    void addDep(uint32_t rel, uint32_t f, uint32_t mask) {
        for (uint32_t e = m32(rel + 0x34); !isEnd(e); e = m32(e + 4))
            if (m32(e + 8) == f) {
                m32(e + 0xC) |= mask;
                return;
            }
        uint32_t e = alloc(DEP_SIZE), p = m32(rel + 0x30);
        m32(e) = p;
        m32(e + 4) = m32(p + 4);
        m32(p + 4) = e;
        m32(rel + 0x30) = e;
        m32(e + 8) = f;
        m32(e + 0xC) = mask;
    }
    // RemoveDependent (0x767FA0): clear mask bits, drop the entry at 0.
    void removeDep(uint32_t rel, uint32_t f, uint32_t mask) {
        for (uint32_t e = m32(rel + 0x34); !isEnd(e); e = m32(e + 4))
            if (m32(e + 8) == f) {
                m32(e + 0xC) &= ~mask;
                if (!m32(e + 0xC)) {
                    unlink(e);
                    free((void *)(uintptr_t)e);
                }
                return;
            }
    }
    void clearPoint(int fi, int idx) {
        uint32_t f = frames[fi], p = m32(f + 4 + 4 * idx);
        if (!p) return;
        removeDep(m32(p + 0xC), f, 1u << idx);
        free((void *)(uintptr_t)p);
        m32(f + 4 + 4 * idx) = 0;
    }
    void setPoint(int fi, int idx, int ri) {
        clearPoint(fi, idx);
        uint32_t f = frames[fi], r = frames[ri], p = alloc(POINT_SIZE);
        m32(p) = (uint32_t)(uintptr_t)g_point_vtbl;
        m32(p + 0xC) = r;
        m32(f + 4 + 4 * idx) = p;
        addDep(r, f, 1u << idx);
    }
    // A dependents entry with no point behind it (the fast path must ignore it).
    void staleDep(int ri, int fi) { addDep(frames[ri], frames[fi], 1u << 9); }

    bool verify = false;
    Stats stats = {};
    uint32_t mismatchCalls = 0;
    // World B: the DLLs' detour body (queueFast, client's code on fallback).
    void queue(int fi) {
        uint32_t f = frames[fi];
        if (!fast) return queueReference(g, f);
        auto onMismatch = [this](uint32_t, uint32_t, uint32_t, uint32_t) { mismatchCalls++; };
        if (!queueFast(g, f, verify, stats, onMismatch)) queueReference(g, f);
        paths[PATH_NONE] = stats.none;
        paths[PATH_ONE] = stats.one;
        paths[PATH_WALK] = stats.walk;
        paths[PATH_FALLBACK] = stats.fallback;
    }
    // One step of 0x768ED0: resizing the head queues its dependents, then it leaves.
    bool resizeHead() {
        uint32_t h = m32(sentinel + 4);
        if (isEnd(h)) return false;
        std::vector<uint32_t> deps;
        for (uint32_t e = m32(h + 0x34); !isEnd(e); e = m32(e + 4)) deps.push_back(m32(e + 8));
        for (uint32_t d : deps) queue(index(d));
        unlink(h + linkOffset);
        return true;
    }
    void dropRandom(int fi) {
        uint32_t f = frames[fi];
        if (pending(g, f)) unlink(f + linkOffset);
    }
    std::vector<int> order() const {
        std::vector<int> out;
        for (uint32_t e = m32(sentinel + 4); !isEnd(e); e = m32(e + linkOffset + 4)) {
            out.push_back(index(e) * 256 + m8(e + RETRY));
            if (out.size() > frames.size()) break; // broken list
        }
        return out;
    }
    // Links consistent both ways.
    bool consistent() const {
        uint32_t prev = sentinel;
        size_t n = 0;
        for (uint32_t e = m32(sentinel + 4); !isEnd(e); e = m32(e + linkOffset + 4)) {
            if (m32(e + linkOffset) != prev || ++n > frames.size()) return false;
            prev = e + linkOffset;
        }
        return m32(sentinel) == prev;
    }
};

static Stats g_total;
static uint32_t g_mismatch_calls;

static bool runRandom(uint32_t seed, int n, int ops, bool trees, uint64_t *paths, bool verify = false) {
    std::mt19937 rng(seed);
    auto R = [&](int k) { return (int)(rng() % (uint32_t)k); };
    World a(n, false), b(n, true);
    b.verify = verify;
    auto both = [&](auto fn) {
        fn(a);
        fn(b);
    };
    // Initial anchors: random, or trees (each frame anchored to an earlier one).
    for (int i = 1; i < n; i++) {
        int np = 1 + R(3);
        for (int k = 0; k < np; k++) {
            int idx = R(9), rel = trees ? R(i) : R(n);
            if (rel == i) continue;
            both([&](World &w) { w.setPoint(i, idx, rel); });
        }
    }
    // A hub with many dependents (exercises the MAX_CAND fallback).
    if (n > 80)
        for (int i = 1; i < 60; i++) both([&](World &w) { w.setPoint(i, 8, 0); });
    for (int op = 0; op < ops; op++) {
        int kind = R(100);
        if (kind < 45) {
            int f = R(n);
            both([&](World &w) { w.queue(f); });
        } else if (kind < 65) {
            both([&](World &w) { w.resizeHead(); });
        } else if (kind < 75) {
            int f = R(n);
            both([&](World &w) { w.dropRandom(f); });
        } else if (kind < 90) {
            int f = R(n), idx = R(9), rel = R(n);
            if (rel != f) both([&](World &w) { w.setPoint(f, idx, rel); });
        } else if (kind < 97) {
            int f = R(n), idx = R(9);
            both([&](World &w) { w.clearPoint(f, idx); });
        } else {
            int f = R(n), r = R(n);
            if (f != r) both([&](World &w) { w.staleDep(r, f); });
        }
        if (a.order() != b.order() || !b.consistent() || !a.consistent()) {
            printf("    seed %u: lists differ after op %d (kind %d)\n", seed, op, kind);
            return false;
        }
    }
    for (int i = 0; i < 4; i++) paths[i] += b.paths[i];
    const Stats &s = b.stats;
    g_total.calls += s.calls;
    g_total.already += s.already;
    g_total.verified += s.verified;
    g_total.mismatches += s.mismatches;
    g_mismatch_calls += b.mismatchCalls;
    if (s.calls != s.already + s.none + s.one + s.walk + s.fallback) {
        printf("    seed %u: stats do not add up\n", seed);
        return false;
    }
    return true;
}

// Nameplate-like pass: plates each with a small tree of frames anchored to
// it, all plates queued (they moved), then the pass lays out everything.
static double timePass(bool fast, int plates, int perPlate, int reps, uint64_t *calls) {
    int n = plates * perPlate;
    World w(n, fast);
    std::mt19937 rng(7);
    for (int p = 0; p < plates; p++)
        for (int k = 1; k < perPlate; k++) {
            int parent = p * perPlate + (k <= 3 ? 0 : 1 + (int)(rng() % 3)); // depth 2-3
            w.setPoint(p * perPlate + k, 0, parent);
            if (k % 2) w.setPoint(p * perPlate + k, 2, parent);
        }
    auto t0 = std::chrono::steady_clock::now();
    uint64_t q = 0;
    for (int r = 0; r < reps; r++) {
        for (int p = 0; p < plates; p++) w.queue(p * perPlate);
        q += plates;
        while (true) {
            uint32_t h = m32(w.sentinel + 4);
            if (isEnd(h)) break;
            for (uint32_t e = m32(h + 0x34); !isEnd(e); e = m32(e + 4)) q++;
            w.resizeHead();
        }
    }
    double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    *calls = q;
    return us / reps;
}

int main() {
    printf("test_uilayout\n");
    uint64_t paths[4] = {};
    bool ok = true;
    for (uint32_t seed = 1; seed <= 300 && ok; seed++)
        ok = runRandom(seed, seed % 3 == 0 ? 120 : 8 + (int)(seed % 50), 4000, seed % 2 == 0, paths);
    check("random graphs (300 x 4000 ops): same list order and retries", ok);
    printf("    fast paths: %llu none, %llu one, %llu walk, %llu fallback\n", (unsigned long long)paths[0],
           (unsigned long long)paths[1], (unsigned long long)paths[2], (unsigned long long)paths[3]);
    check("all four paths exercised", paths[0] && paths[1] && paths[2] && paths[3]);
    check("stats: already-queued calls counted, no verify when off", g_total.already > 0 && !g_total.verified);

    // Verify mode (DucielPerf_LayoutQueueVerify / UILayoutFix_Verify): the
    // client's search also runs; no mismatch is expected.
    g_total = {};
    uint64_t vpaths[4] = {};
    ok = true;
    for (uint32_t seed = 1001; seed <= 1100 && ok; seed++)
        ok = runRandom(seed, seed % 3 == 0 ? 120 : 8 + (int)(seed % 50), 2000, seed % 2 == 0, vpaths, true);
    printf("    verify: %u calls, %u verified, %u mismatches\n", g_total.calls, g_total.verified,
           g_total.mismatches);
    check("verify mode (100 x 2000 ops): same lists, every insert verified, 0 mismatches",
          ok && g_total.verified == vpaths[0] + vpaths[1] + vpaths[2] && g_total.mismatches == 0 &&
              g_mismatch_calls == 0);

    // Double-hook guard (uilayout_guard.h), both load orders in this process.
    {
        HANDLE dp[2] = {}, fx = nullptr;
        bool first = claimForDucielperf(dp) == CLAIM_OK && dp[0] && dp[1];
        bool fxSkips = claimForUilayoutfix(&fx) == CLAIM_DUCIELPERF && !fx;
        closeMutex(dp[0]);
        closeMutex(dp[1]);
        check("guard: ducielperf first -> uilayoutfix.dll inactive", first && fxSkips);
        bool fxFirst = claimForUilayoutfix(&fx) == CLAIM_OK && fx;
        HANDLE dp2[2] = {};
        bool dpSkips = claimForDucielperf(dp2) == CLAIM_UILAYOUTFIX && !dp2[0] && !dp2[1];
        HANDLE fx2 = nullptr;
        bool secondFx = claimForUilayoutfix(&fx2) == CLAIM_UILAYOUTFIX && !fx2;
        closeMutex(fx);
        check("guard: uilayoutfix.dll first -> ducielperf skips, 2nd copy inactive", fxFirst && dpSkips && secondFx);
        HANDLE dp3[2] = {};
        bool again = claimForDucielperf(dp3) == CLAIM_OK;
        closeMutex(dp3[0]);
        closeMutex(dp3[1]);
        check("guard: free again once released", again);
    }

    // Byte check on fake copies.
    for (const Region &r : k_regions) {
        std::vector<uint8_t> buf(r.code, r.code + r.len);
        bool good = checkRegion(r, buf.data()) < 0;
        buf[r.len - 1] ^= 0xFF;
        bool bad = checkRegion(r, buf.data()) == (int)r.len - 1;
        buf[r.len - 1] ^= 0xFF;
        buf[0] = 0xE9;
        bool jmp = (checkRegion(r, buf.data()) < 0) == r.hookable;
        char what[96];
        snprintf(what, sizeof what, "byte check 0x%X: client ok, changed byte found, E9 %s", r.addr,
                 r.hookable ? "accepted" : "rejected");
        check(what, good && bad && jmp);
    }

    uint64_t qa = 0, qb = 0;
    double ta = timePass(false, 106, 15, 200, &qa), tb = timePass(true, 106, 15, 200, &qb);
    printf("    106 plates x 15 frames, %llu queue calls per pass: client %.0f us, fix %.0f us per pass (host)\n",
           (unsigned long long)(qa / 200), ta, tb);
    check("fix faster on the nameplate pass", tb < ta && qa == qb);

    printf(g_failures ? "test_uilayout: %d FAILED\n" : "test_uilayout: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
