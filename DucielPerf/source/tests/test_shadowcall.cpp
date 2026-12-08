// Tests for shadow calls (src/core/shadowcall_core.h) and the demo target
// (src/modules/normalize_core.h). 32-bit, with MinHook: the demo hooks an
// executable copy of the client's 0x6720F0 exactly like the DLL hooks the original.
//
//   1. comparison: bit-exact, ulps, absolute epsilon, NaN, signed zero, loose
//      bytes, SKIP, strided arrays, return values;
//   2. the mechanics on a toy function: modes, one call in N, the game keeps
//      the client's result, mismatch reports, recursion, size limits;
//   3. the demo under the x87 control words 0x027F (53-bit, the client's) and
//      0x007F (24-bit, what D3D9/DXVK would set without D3DCREATE_FPU_PRESERVE):
//      which SSE2 port is bit-exact under which, and the hook off = client bytes.
//      With WoW.exe (WOW_EXE or D:/OctoWoW/WoW.exe) the test's copy of the
//      bytes is checked against the real file.
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "MinHook.h"
#include "../src/core/shadowcall_core.h"
#include "../src/modules/normalize_core.h"

using namespace shadow;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint32_t bits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}
static float fromBits(uint32_t b) {
    float f;
    memcpy(&f, &b, 4);
    return f;
}
static uint64_t bits64(double f) {
    uint64_t b;
    memcpy(&b, &f, 8);
    return b;
}

// Captured reports.
static char g_log[1 << 16];
static size_t g_loglen;
static int g_reports;
static void sinkWrite(void *, const char *text) {
    g_reports++;
    size_t n = strlen(text);
    if (g_loglen + n < sizeof g_log) memcpy(g_log + g_loglen, text, n), g_loglen += n, g_log[g_loglen] = 0;
}
static void clearLog() { g_loglen = 0, g_log[0] = 0, g_reports = 0; }
static int countIn(const char *hay, const char *needle) {
    int n = 0;
    for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle)) n++;
    return n;
}

// The first report in the captured log, as an example of the diff log.
static void printFirstReport() {
    const char *first = strstr(g_log, "MISMATCH"), *m = first;
    if (!m) return;
    while (m > g_log && m[-1] != '\n') m--;
    const char *e = strstr(first + 8, "MISMATCH");
    while (e && e > m && e[-1] != '\n') e--;
    printf("  --- first report ---\n%.*s  ---\n", (int)(e ? e - m : (long)strlen(m)), m);
}

static void setCw(uint16_t cw) { __asm__ __volatile__("fldcw %0" : : "m"(cw)); }

// --- 1. Comparison --------------------------------------------------------------------------
static void testCompare() {
    printf(" comparison\n");
    Diff ctx = {"r", "f", 0, 0, 0, 1, 0, 0, 0, 0, 0, 0};
    check("ulps: 1.0 and the next float are 1 apart", ulps32(bits(1.0f), bits(1.0f) + 1) == 1);
    check("ulps: +0 and -0 are 0 apart, the two smallest denormals 2", ulps32(0, 0x80000000u) == 0 &&
                                                                          ulps32(1, 0x80000001u) == 2);
    check("ulps: -1.0 and 1.0 are 2 x 0x3F800000 apart", ulps32(bits(-1.0f), bits(1.0f)) == 2u * 0x3F800000u);
    check("ulps (double): 1.0 and the next double, across zero", ulps64(bits64(1.0), bits64(1.0) + 1) == 1 &&
                                                                     ulps64(1, 0x8000000000000001ull) == 2);
    {
        Compare c;
        check("bit-exact: equal floats match", c.value(K_F32, bits(1.5f), bits(1.5f), 0, 0, ctx) && !c.inexact);
        check("bit-exact: +0 vs -0 differ", !c.value(K_F32, bits(0.0f), bits(-0.0f), 0, 0, ctx));
        check("bit-exact: 1 ulp apart differ", !c.value(K_F32, bits(1.0f), bits(1.0f) + 1, 0, 0, ctx));
        check("the differences are recorded with their ulps", c.total == 2 && c.d[1].ulps == 1 && c.d[1].kind == K_F32);
    }
    {
        Compare c;
        check("1 ulp tolerance: 1 ulp apart matches, flagged inexact",
              c.value(K_F32, bits(1.0f), bits(1.0f) + 1, 1, 0, ctx) && c.inexact && c.total == 0);
        check("1 ulp tolerance: 2 ulps apart differ", !c.value(K_F32, bits(1.0f), bits(1.0f) + 2, 1, 0, ctx));
        check("1 ulp tolerance: +0 vs -0 match", c.value(K_F32, bits(0.0f), bits(-0.0f), 1, 0, ctx));
        check("abs epsilon 0.01: 1.0 vs 1.005 match, 1.0 vs 1.02 differ",
              c.value(K_F32, bits(1.0f), bits(1.005f), 0, 0.01, ctx) &&
                  !c.value(K_F32, bits(1.0f), bits(1.02f), 0, 0.01, ctx));
        check("worst ulps / abs seen are kept", c.worst_ulps >= 2 && c.worst_abs > 0.019);
    }
    {
        Compare c;
        uint32_t qnan = 0x7FC00000u, qnan2 = 0x7FC00001u, indef = 0xFFC00000u;
        check("NaN: same bits match bit-exact", c.value(K_F32, qnan, qnan, 0, 0, ctx));
        check("NaN: other payload differs bit-exact, matches with a tolerance",
              !c.value(K_F32, qnan, qnan2, 0, 0, ctx) && c.value(K_F32, indef, qnan2, 1, 0, ctx));
        check("NaN vs a number differs even with a tolerance",
              !c.value(K_F32, qnan, bits(1.0f), 1000, 1e9, ctx) && c.d[c.nd - 1].ulps == 0xFFFFFFFFu);
        check("inf vs inf matches, inf vs max float differs",
              c.value(K_F32, 0x7F800000u, 0x7F800000u, 0, 0, ctx) &&
                  !c.value(K_F32, 0x7F800000u, 0x7F7FFFFFu, 0, 0, ctx));
        check("double 1 ulp tolerance", c.value(K_F64, bits64(2.0), bits64(2.0) + 1, 1, 0, ctx) &&
                                            !c.value(K_F64, bits64(2.0), bits64(2.0) + 2, 1, 0, ctx));
        check("integers: exact only", c.value(K_I32, (uint64_t)-5, (uint64_t)-5, 9, 9, ctx) &&
                                          !c.value(K_U32, 5, 6, 9, 9, ctx));
    }
    // Regions.
    struct S {
        float pos[3];
        int32_t id;
        uint8_t flags, pad[3];
        uint32_t scratch;
    };
    static_assert(sizeof(S) == 24, "layout");
    const Field fs[] = {f32("pos", 0, 3), i32("id", 12), u8("flags", 16), skip("scratch", 20, 4)};
    S a[4] = {}, b[4] = {};
    for (int i = 0; i < 4; i++) a[i].pos[1] = b[i].pos[1] = 1.0f * i, a[i].id = b[i].id = i;
    {
        Compare c;
        Region r = {"arr", (uint8_t *)a, sizeof a, sizeof(S), fs, 4};
        b[2].pos[1] = fromBits(bits(2.0f) + 1); // one float
        b[3].pad[1] = 9;                        // padding no field covers
        b[1].scratch = 0xDEAD;                  // SKIP
        compareRegion(r, (uint8_t *)a, (uint8_t *)b, c);
        check("strided region: the float and the padding byte differ, SKIP ignored", c.total == 2);
        check("the float is [2].pos[1], 1 ulp",
              c.d[0].elem == 2 && c.d[0].index == 1 && (c.d[0].arr & 3) == 3 && !strcmp(c.d[0].field, "pos") && c.d[0].ulps == 1);
        check("the padding is loose bytes at its offset in the region",
              c.d[1].field == nullptr && c.d[1].byte_off == 3 * 24 + 18 && c.d[1].count == 1);
        check("values compared: 4 x (3 + 1 + 1)", c.compared == 20);
    }
    {
        uint8_t x[16] = {}, y[16] = {};
        y[2] = y[3] = 1, y[9] = 7;
        Compare c;
        Region r = {"raw", x, 16, 0, nullptr, 0};
        compareRegion(r, x, y, c);
        check("no fields: runs of differing bytes, one difference each", c.total == 2 && c.d[0].count == 2 &&
                                                                              c.d[0].byte_off == 2 && c.d[1].byte_off == 9);
    }
    {
        Compare c;
        compareReturn(1.0f, fromBits(bits(1.0f) + 1), 1, 0, c);
        compareReturn(3, 4, 0, 0, c);
        compareReturn((void *)0x1000, (void *)0x1000, 0, 0, c);
        check("return values: float within 1 ulp, int differs, pointer equal",
              c.total == 1 && !strcmp(c.d[0].region, "return") && c.d[0].kind == K_U32 && c.inexact);
    }
    {
        Regions rg;
        int v[10];
        rg.add("null", nullptr, 8);
        for (int i = 0; i < MAX_REGIONS; i++) rg.add("v", &v[i], 4);
        check("a null region is left out", rg.n == MAX_REGIONS && !rg.overflow);
        rg.add("one too many", &v[9], 4);
        check("more than MAX_REGIONS: overflow", rg.overflow && rg.total() == 4 * MAX_REGIONS);
    }
    {
        Regions rg;
        rg.add("arr", a, sizeof a, fs, sizeof(S));
        rg.add("one", a, sizeof(S), fs);
        rg.add("raw", a, 8);
        check("add(fields array [, stride]) keeps every field and the stride",
              rg.n == 3 && rg.r[0].nfields == 4 && rg.r[0].stride == 24 && rg.r[1].nfields == 4 &&
                  rg.r[1].stride == 0 && rg.r[2].nfields == 0);
    }
    {
        char buf[64];
        Out o = {buf, sizeof buf};
        for (int i = 0; i < 20; i++) o.f("0123456789");
        check("text output stops at the buffer end", strlen(buf) == sizeof buf - 1);
    }
    check("control word names", !strcmp(cwPrecision(0x027F), "53-bit") && !strcmp(cwPrecision(0x007F), "24-bit") &&
                                    !strcmp(cwPrecision(0x037F), "64-bit") && !strcmp(cwRounding(0x0E7F), "toward zero"));
}

// --- 2. Mechanics on a toy function -----------------------------------------------------------
struct Acc {
    int32_t sum;
    float scale;
    uint32_t calls;
};
typedef int(__cdecl *AccFn)(Acc *, int, const int *);
static int g_orig_calls, g_repl_calls;

static int __cdecl accOrig(Acc *a, int x, const int *in) {
    g_orig_calls++;
    a->sum += x + *in;
    a->scale *= 2;
    a->calls++;
    return a->sum;
}
static int __cdecl accGood(Acc *a, int x, const int *in) {
    g_repl_calls++;
    a->sum += *in + x;
    a->scale += a->scale;
    a->calls++;
    return a->sum;
}
// Wrong when x == 7: one more in sum and return; and writes the input-only value.
static int __cdecl accBad(Acc *a, int x, const int *in) {
    g_repl_calls++;
    a->sum += x + *in + (x == 7);
    a->scale *= 2;
    a->calls++;
    if (x == 7) *(int *)in = 99;
    return a->sum;
}

static const Field k_acc[] = {i32("sum", 0), f32("scale", 4), u32("calls", 8)};
static void declAcc(Regions &r, Acc *a, int, const int *in) {
    r.add("acc", a, sizeof *a, k_acc);
    r.add("in", in, 4);
}

static Target<AccFn> g_acc;
static int __cdecl accDetour(Acc *a, int x, const int *in) { return shadow::call<&declAcc>(g_acc, a, x, in); }

// Recursion: the replacement calls the detour again.
static int __cdecl accRecurse(Acc *a, int x, const int *in) {
    if (x > 0) accDetour(a, x - 1, in);
    return accGood(a, 0, in) + 0 * x;
}

static uint8_t g_scratch[4096];

static void resetAcc(AccFn repl, Mode m, uint32_t every) {
    g_acc = {};
    g_acc.name = "acc";
    g_acc.orig = &accOrig;
    g_acc.repl = repl;
    g_acc.mode = m;
    g_acc.log_max = 3;
    g_acc.scratch = g_scratch;
    g_acc.scratch_cap = sizeof g_scratch;
    g_acc.sink = {&sinkWrite, nullptr};
    setEvery(g_acc, every);
    g_orig_calls = g_repl_calls = 0;
    clearLog();
}

static void testMechanics() {
    printf(" mechanics (toy function)\n");
    const int in0 = 5;
    {
        resetAcc(&accGood, OFF, 4);
        Acc a = {0, 1, 0};
        int in = in0;
        for (int i = 0; i < 10; i++) accDetour(&a, i, &in);
        check("OFF: only the client's function, nothing counted",
              g_orig_calls == 10 && g_repl_calls == 0 && g_acc.st.seen == 0);
    }
    {
        resetAcc(&accGood, ON, 4);
        Acc a = {0, 1, 0};
        int in = in0;
        for (int i = 0; i < 10; i++) accDetour(&a, i, &in);
        check("ON: only the replacement", g_orig_calls == 0 && g_repl_calls == 10 && a.sum == 45 + 50);
    }
    {
        resetAcc(&accGood, CHECK, 4);
        Acc a = {0, 1, 0}, ref = {0, 1, 0};
        int in = in0;
        int ra = 0, rr = 0;
        for (int i = 0; i < 100; i++) ra += accDetour(&a, i, &in), rr += accOrig(&ref, i, &in);
        const Stats &s = g_acc.st;
        check("CHECK every 4: 100 seen, 25 checked, 25 replacement runs", s.seen == 100 && s.checked == 25 &&
                                                                         g_repl_calls == 25 && g_orig_calls == 200);
        check("CHECK: state and results are the client's alone (inputs put back)",
              !memcmp(&a, &ref, sizeof a) && ra == rr);
        check("good replacement: all bit-exact, no report but the first-check note",
              s.bitexact == 25 && s.mismatches == 0 && g_reports == 1 && strstr(g_log, "first check") &&
                  strstr(g_log, "x87 CW 0x"));
    }
    {
        resetAcc(&accBad, CHECK, 1);
        Acc a = {0, 1, 0}, ref = {0, 1, 0};
        int ra = 0, rr = 0;
        for (int round = 0; round < 5; round++)
            for (int i = 0; i < 10; i++) {
                int in = in0, in2 = in0;
                ra += accDetour(&a, i, &in), rr += accOrig(&ref, i, &in2);
                if (in != in0) check("the input the replacement wrote is put back", false);
            }
        const Stats &s = g_acc.st;
        check("bad replacement: 5 mismatching calls of 50, 3 values each", s.checked == 50 && s.mismatches == 5 &&
                                                                              s.values_differ == 15 && s.bitexact == 45);
        check("the game kept the client's results", !memcmp(&a, &ref, sizeof a) && ra == rr);
        check("log_max 3: first-check note + 3 reports", g_reports == 4 && s.logged == 3 &&
                                                             countIn(g_log, "MISMATCH") == 3);
        check("report: arguments, inputs by field, differences",
              strstr(g_log, "args: 0x") && strstr(g_log, ", 0x7, 0x") && strstr(g_log, "  in acc @0x") &&
                  strstr(g_log, "    sum = ") && strstr(g_log, "differences (client vs replacement)"));
        check("report: return value, sum, and the written input as loose bytes",
              strstr(g_log, "    return: ") && strstr(g_log, "    acc.sum: ") &&
                  strstr(g_log, "    in +0x0 (1 bytes not in a field): 05 vs 63"));
        if (g_failures) printf("%s\n", g_log);
    }
    {
        resetAcc(&accRecurse, CHECK, 1);
        Acc a = {0, 1, 0};
        int in = in0;
        accDetour(&a, 3, &in);
        const Stats &s = g_acc.st;
        check("recursion: the inner call runs unchecked (busy), no deadlock", s.checked == 1 && s.skipped_busy == 1);
    }
    {
        resetAcc(&accGood, CHECK, 1);
        g_acc.scratch_cap = 3 * (sizeof(Acc) + 4) - 1;
        Acc a = {0, 1, 0};
        int in = in0;
        accDetour(&a, 1, &in);
        check("scratch too small: skipped, client's function runs", g_acc.st.skipped_size == 1 &&
                                                                       g_acc.st.checked == 0 && g_orig_calls == 1);
    }
}

// --- 3. The demo target: x87 normalize vs SSE2 ports -------------------------------------
static Target<normalize::Fn> g_norm;
static bool g_norm_tol; // declare with a 1 ulp tolerance instead of bit-exact
static const Field k_tol[] = {f32("v", 0, 3, 1)};
static void declTol(Regions &r, float *v, uint32_t) { r.add("vec", v, 12, k_tol); }
static void __fastcall normDetour(float *v, uint32_t edx) {
    if (g_norm_tol) shadow::call<&declTol>(g_norm, v, edx);
    else shadow::call<&normalize::declare>(g_norm, v, edx);
}

static const float g_one = 1.0f; // the client's 1.0f at 0x7FF9D8, for the copy

static uint32_t g_rng = 12345;
static uint32_t rnd() {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 17, g_rng ^= g_rng << 5;
    return g_rng;
}
// A float with a random sign and mantissa and an exponent in [lo, hi].
static float rndFloat(int lo, int hi) {
    int e = lo + (int)(rnd() % (uint32_t)(hi - lo + 1));
    return ldexpf((rnd() & 1 ? -1.0f : 1.0f) * (1.0f + (rnd() & 0x7FFFFF) / 8388608.0f), e);
}

static Stats runNormalize(normalize::Fn call, normalize::Fn repl, bool tol, int n, int lo, int hi, uint16_t cw) {
    g_norm.repl = repl;
    g_norm.st = {};
    g_norm.mode = CHECK;
    setEvery(g_norm, 1);
    g_norm_tol = tol;
    g_rng = 12345;
    clearLog();
    setCw(cw);
    for (int i = 0; i < n; i++) {
        float v[3] = {rndFloat(lo, hi), rndFloat(lo, hi), rndFloat(lo, hi)};
        if (i % 7 == 0) v[rnd() % 3] = 0; // axis-aligned and planar vectors
        call(v, 0);
    }
    setCw(0x027F);
    return g_norm.st;
}

static bool wowBytes(uint8_t *out, size_t n) {
    const char *path = getenv("WOW_EXE");
    FILE *f = fopen(path ? path : "D:/OctoWoW/WoW.exe", "rb");
    if (!f) return false;
    // .text: raw 0x1000 = VA 0x401000
    bool ok = fseek(f, (long)(normalize::ADDR - 0x400000), SEEK_SET) == 0 && fread(out, 1, n, f) == n;
    fclose(f);
    return ok;
}

static void testNormalize() {
    printf(" demo target: 0x6720F0 normalize (x87) vs SSE2 ports\n");
    uint8_t file[sizeof normalize::k_bytes];
    if (wowBytes(file, sizeof file))
        check("WoW.exe 0x6720F0 = the 59 bytes in normalize_core.h", !memcmp(file, normalize::k_bytes, sizeof file));
    else
        printf("  (WoW.exe not found: real bytes not compared)\n");

    uint8_t *code = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(code, normalize::k_bytes, sizeof normalize::k_bytes);
    const float *one = &g_one;
    memcpy(code + normalize::CONST_ONE_OFFSET, &one, 4);
    uint8_t patched[sizeof normalize::k_bytes];
    memcpy(patched, code, sizeof patched);
    normalize::Fn client = (normalize::Fn)code;

    // The copy works: (3, 4, 0) -> (0.6, 0.8, 0).
    float v[3] = {3, 4, 0};
    setCw(0x027F);
    client(v, 0);
    check("the copy of the client's code normalizes (3,4,0)", fabsf(v[0] - 0.6f) < 1e-7f && fabsf(v[1] - 0.8f) < 1e-7f &&
                                                                  v[2] == 0);

    g_norm.name = "normalize";
    g_norm.log_max = 2;
    static uint8_t scratch[256];
    g_norm.scratch = scratch;
    g_norm.scratch_cap = sizeof scratch;
    g_norm.sink = {&sinkWrite, nullptr};
    bool hooked = MH_Initialize() == MH_OK && MH_CreateHook(code, (void *)&normDetour, (void **)&g_norm.orig) == MH_OK &&
                  MH_EnableHook(code) == MH_OK;
    check("MinHook on the copy", hooked);
    if (!hooked) return;

    const int N = 200000;
    Stats s;
    // The client's control word: 53-bit precision.
    s = runNormalize(client, &normalize::replDouble, false, N, -60, 60, 0x027F);
    printf("  CW 0x027F, double port: %u checked, %u bit-exact, %u mismatching, worst %u ulps\n", s.checked,
           s.bitexact, s.mismatches, s.worst_ulps);
    check("CW 0x027F: the double port is bit-exact (exponents -60..60)", s.checked == (uint32_t)N && s.bitexact == s.checked);
    check("the checked calls saw CW 0x027F", s.cw_first == 0x027F && s.cw_changes == 0);
    s = runNormalize(client, &normalize::replDouble, false, N / 4, -126, 127, 0x027F);
    check("CW 0x027F: the double port is bit-exact over the whole float range", s.bitexact == s.checked);
    s = runNormalize(client, &normalize::replFloat, false, N, -60, 60, 0x027F);
    printf("  CW 0x027F, float port: %u checked, %u bit-exact, %u mismatching, worst %u ulps\n", s.checked,
           s.bitexact, s.mismatches, s.worst_ulps);
    check("CW 0x027F: the float port differs, by a few ulps", s.mismatches > 0 && s.worst_ulps <= 4);
    check("its first mismatches are logged with the inputs", countIn(g_log, "MISMATCH") == 2 &&
                                                                 strstr(g_log, "    v[2] = ") &&
                                                                 strstr(g_log, "(53-bit, nearest)"));
    printFirstReport();
    uint32_t exact_mismatches = s.mismatches;
    s = runNormalize(client, &normalize::replFloat, true, N, -60, 60, 0x027F);
    check("1 ulp tolerance per field: most of those mismatches now pass (within tolerance)",
          s.within > 0 && s.mismatches < exact_mismatches / 10);
    printf("  float port with 1 ulp tolerance: %u within, %u mismatching\n", s.within, s.mismatches);

    // A 24-bit control word (what D3D9 / DXVK set without D3DCREATE_FPU_PRESERVE).
    s = runNormalize(client, &normalize::replFloat, false, N, -40, 40, 0x007F);
    printf("  CW 0x007F, float port: %u checked, %u bit-exact, %u mismatching\n", s.checked, s.bitexact, s.mismatches);
    check("CW 0x007F: the float port is bit-exact (no square leaves float range)", s.bitexact == s.checked);
    check("the checked calls saw CW 0x007F", s.cw_first == 0x007F);
    s = runNormalize(client, &normalize::replDouble, false, N, -40, 40, 0x007F);
    check("CW 0x007F: the double port differs", s.mismatches > 0);
    s = runNormalize(client, &normalize::replFloat, false, N / 4, 64, 100, 0x007F);
    check("CW 0x007F, |x| >= 2^64: squares overflow float, the x87 range does not: float port differs",
          s.mismatches > 0);

    // Special values, CW 0x027F, double port.
    {
        g_norm.repl = &normalize::replDouble;
        g_norm.st = {};
        g_norm_tol = false;
        setCw(0x027F);
        const float inf = fromBits(0x7F800000u), nan = fromBits(0x7FC12345u), den = fromBits(1);
        float cases[][3] = {{0, 0, 0}, {-0.0f, 0, 0}, {inf, 1, 2}, {nan, 1, 2}, {den, den, 0}, {3e38f, 3e38f, 3e38f},
                            {1e-45f, 0, 0}};
        uint32_t out0[3] = {0};
        for (auto &c : cases) {
            client(c, 0);
            if (&c == &cases[0]) memcpy(out0, c, 12);
        }
        check("special values (zero, inf, NaN, denormals, huge): double port bit-exact",
              g_norm.st.checked == 7 && g_norm.st.bitexact == 7);
        check("a zero vector gives the x87 indefinite NaN 0xFFC00000", out0[0] == 0xFFC00000u && out0[2] == 0xFFC00000u);
    }

    // OFF: the hook is disabled, the client's bytes are back (no cost at all).
    g_norm.mode = OFF;
    MH_DisableHook(code);
    check("hook off: the code bytes are the client's again", !memcmp(code, patched, sizeof patched));
    g_norm.st = {};
    float w[3] = {1, 2, 2};
    client(w, 0);
    check("hook off: nothing runs through the detour", g_norm.st.seen == 0 && fabsf(w[0] - 1.0f / 3) < 1e-7f);
    MH_Uninitialize();
}

int main() {
    printf("test_shadowcall\n");
    uint16_t cw0;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw0));
    printf("  (this test process started with x87 CW 0x%04X)\n", cw0);
    testCompare();
    testMechanics();
    testNormalize();
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
