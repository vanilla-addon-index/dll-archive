// Test for the OS scheduling logic (src/modules/ossched_core.h): CPU set
// buffer parsing, topology summary, P-core choice, per-key decisions.
#include <stdio.h>
#include <string.h>

#include "../src/modules/ossched_core.h"

using namespace ossched;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// Writes one 32-byte SYSTEM_CPU_SET_INFORMATION entry.
static size_t put(uint8_t *b, uint32_t id, uint8_t lp, uint8_t core, uint8_t eff, uint8_t flags = 0,
                  uint32_t type = 0, uint32_t size = 32) {
    memset(b, 0, size);
    memcpy(b, &size, 4);
    memcpy(b + 4, &type, 4);
    memcpy(b + 8, &id, 4);
    uint16_t group = 0;
    memcpy(b + 12, &group, 2);
    b[14] = lp;
    b[15] = core;
    b[18] = eff;
    b[19] = flags;
    return size;
}

// Intel 12700-like: 8 P-cores with SMT (class 1), 4 E-cores (class 0) = 20 threads.
static size_t hybrid(uint8_t *b) {
    size_t o = 0;
    uint8_t lp = 0;
    for (uint8_t c = 0; c < 8; c++)
        for (int t = 0; t < 2; t++, lp++) o += put(b + o, 0x100 + lp, lp, c, 1);
    for (uint8_t c = 8; c < 12; c++, lp++) o += put(b + o, 0x100 + lp, lp, c, 0);
    return o;
}

int main() {
    printf("test_ossched\n");
    uint8_t buf[64 * 32];
    CpuSet sets[64];
    uint32_t ids[64];

    // --- Hybrid CPU
    size_t len = hybrid(buf);
    int n = parseCpuSets(buf, len, sets, 64);
    check("hybrid: 20 entries parsed", n == 20);
    check("hybrid: fields read at their offsets", sets[3].id == 0x103 && sets[3].lp == 3 && sets[3].core == 1 &&
                                                       sets[3].eff == 1 && sets[19].eff == 0 && sets[19].core == 11);
    Topology t = summarize(sets, n);
    check("hybrid: 12 cores, 20 logical, 2 classes", t.cores == 12 && t.logical == 20 && t.classes == 2 && t.hybrid());
    check("hybrid: class 1 = 8 cores/16 threads, class 0 = 4/4",
          t.coresByClass[1] == 8 && t.logicalByClass[1] == 16 && t.coresByClass[0] == 4 && t.logicalByClass[0] == 4);
    int k = pickPerfCores(sets, n, 0xFFFFFFFFu, ids, 64);
    check("hybrid: the 16 P-core threads picked", k == 16 && ids[0] == 0x100 && ids[15] == 0x10F);

    // Affinity mask without P-core threads 0-3: those are left out.
    k = pickPerfCores(sets, n, 0xFFFFFFF0u, ids, 64);
    check("hybrid: P-cores outside the affinity mask left out", k == 12 && ids[0] == 0x104);
    // Affinity mask with E-cores only: nothing to apply.
    k = pickPerfCores(sets, n, 0xF0000u, ids, 64);
    check("hybrid: E-core-only affinity: nothing picked", k == 0);

    // Sets reserved for another process are skipped, ours kept.
    sets[0].flags = FLAG_ALLOCATED;
    sets[1].flags = FLAG_ALLOCATED | FLAG_ALLOCATED_TO_TARGET;
    k = pickPerfCores(sets, n, 0xFFFFFFFFu, ids, 64);
    check("hybrid: set allocated to another process skipped", k == 15 && ids[0] == 0x101);

    // Three classes (Meteor Lake: LP E-cores 0, E-cores 1, P-cores 2): only the top one.
    {
        size_t o = 0;
        o += put(buf + o, 1, 0, 0, 2);
        o += put(buf + o, 2, 1, 0, 2);
        o += put(buf + o, 3, 2, 1, 1);
        o += put(buf + o, 4, 3, 2, 0);
        int m = parseCpuSets(buf, o, sets, 64);
        Topology t3 = summarize(sets, m);
        int p = pickPerfCores(sets, m, 0xFFFFFFFFu, ids, 64);
        check("3 classes: top class 2, 3 cores, only its 2 threads picked",
              t3.classes == 3 && t3.top == 2 && t3.cores == 3 && p == 2 && ids[0] == 1 && ids[1] == 2);
    }

    // --- Non-hybrid CPU (Ryzen 8 cores / 16 threads): no-op.
    {
        size_t o = 0;
        for (uint8_t lp = 0; lp < 16; lp++) o += put(buf + o, 0x100 + lp, lp, lp / 2, 0);
        int m = parseCpuSets(buf, o, sets, 64);
        Topology tn = summarize(sets, m);
        check("non-hybrid: 8 cores, 16 logical, one class", tn.cores == 8 && tn.logical == 16 && !tn.hybrid());
        check("non-hybrid: nothing picked", pickPerfCores(sets, m, 0xFFFFFFFFu, ids, 64) == 0);
    }

    // --- Parsing robustness
    {
        size_t o = 0;
        o += put(buf + o, 1, 0, 0, 1);
        o += put(buf + o, 9, 0, 0, 0, 0, /*type*/ 7, /*size*/ 24); // unknown type: skipped by its size
        o += put(buf + o, 2, 1, 1, 1, 0, 0, 40);                   // larger entry (future Windows): read
        int m = parseCpuSets(buf, o, sets, 64);
        check("unknown entry type skipped, larger entry read", m == 2 && sets[1].id == 2);
        check("truncated buffer: stops at the cut entry", parseCpuSets(buf, o - 1, sets, 64) == 1);
        check("cap respected", parseCpuSets(buf, o, sets, 1) == 1);
        uint32_t zero = 0;
        memcpy(buf, &zero, 4); // Size 0 would loop forever
        check("zero-size entry: stops", parseCpuSets(buf, o, sets, 64) == 0);
    }

    // --- os_timer
    check("os_timer=0: off", timerAction(0, false) == TIMER_OFF && timerAction(0, true) == TIMER_OFF);
    check("os_timer=1: applied without VanillaFixes", timerAction(1, false) == TIMER_APPLY);
    check("os_timer=1: left to VanillaFixes", timerAction(1, true) == TIMER_SKIP_VF);
    check("os_timer=2: applied with VanillaFixes too", timerAction(2, true) == TIMER_APPLY);

    // --- os_nothrottle (process part)
    check("os_nothrottle=0: no process bits", processThrottleBits(0, false) == 0);
    check("os_nothrottle=1 without VanillaFixes: speed + timer bits",
          processThrottleBits(1, false) == (PT_EXECUTION_SPEED | PT_IGNORE_TIMER_RESOLUTION));
    check("os_nothrottle=1 with VanillaFixes: nothing left to do", processThrottleBits(1, true) == 0);

    // --- os_nothrottle at the first frame
    ThrottleFix f = throttleFix(1, true, 0x1, 0); // as measured after VanillaFixes
    check("after VanillaFixes (control 1): timer bit added", f.need && f.control == 0x5 && f.state == 0 &&
                                                                  f.added == PT_IGNORE_TIMER_RESOLUTION);
    f = throttleFix(1, true, 0x5, 0);
    check("both bits already off: nothing to do", !f.need);
    f = throttleFix(1, true, 0x5, 0x1);
    check("execution speed controlled but throttled: switched off", f.need && f.control == 0x5 && f.state == 0);
    f = throttleFix(1, true, 0x2 | 0x1, 0x2);
    check("other bits kept as they are", f.need && f.control == 0x7 && f.state == 0x2);
    f = throttleFix(1, false, 0xFF, 0xFF);
    check("state not readable: both bits set", f.need && f.control == 0x5 && f.state == 0);
    check("os_nothrottle=0: nothing done at the first frame", !throttleFix(0, true, 0x1, 0x1).need);

    // --- os_wsmin_mb
    WsLimits w = wsLimits(512, 1380u << 10); // Windows' default max: 1380 KB
    check("wsmin 512: min 512 MB, max raised to 576 MB", w.min == (512u << 20) && w.max == (576u << 20));
    w = wsLimits(256, 1024u << 20);
    check("wsmin 256 with a larger max: max kept", w.min == (256u << 20) && w.max == (1024u << 20));
    w = wsLimits(99999, 0);
    check("wsmin clamped to 2048 MB", w.min == ((size_t)WSMIN_MAX_MB << 20) && w.max > w.min);

    printf(g_failures ? "test_ossched: %d FAILED\n" : "test_ossched: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
