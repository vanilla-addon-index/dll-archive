// Tests for the particle vertex builder port (src/modules/particlefill_core.h)
// against the client's own code: WoW.exe (WOW_EXE or D:/OctoWoW/WoW.exe) is
// mapped at its base 0x400000 (this program is linked at another base), and
// 0x7B3A10 runs from the mapped image next to the port on the same inputs:
// random emitters over every flag the code tests (sort, head, tail, the
// screen-aligned and axis variants, spin, thinning, size variance, the pow
// track path, 32 / 64-byte particles, equal depths, NaN, the colour swap of the
// OpenGL device), compared byte for byte (vertex buffer, context, emitter,
// heap count). Then a timing of both on typical emitters.
//
// Without WoW.exe the test says so and passes (nothing to compare against).
#include <windows.h>

#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/particlefill_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// --- WoW.exe at 0x400000 -------------------------------------------------------------------

// The range must be free before the C runtime's heaps take it: the test runs
// itself again as a suspended child with 0x400000.. reserved, and the child
// releases that reservation and maps WoW.exe there.
constexpr uint32_t WOW_IMAGE = 0x92B000;
// With ASLR the loader also randomizes where the thread stacks and early
// regions go (they land in 0x400000..0xD2B000 often): the child is a copy of
// this program with DYNAMIC_BASE / HIGH_ENTROPY_VA cleared, which keeps them
// below 0x400000.
static int runAsChild() {
    char self[MAX_PATH], child[MAX_PATH];
    GetModuleFileNameA(nullptr, self, sizeof self);
    snprintf(child, sizeof child, "%s.child.exe", self);
    {
        FILE *f = fopen(self, "rb");
        if (!f) return printf("  cannot read %s\n", self), 1;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *d = (uint8_t *)malloc(n);
        size_t got = fread(d, 1, n, f);
        fclose(f);
        uint32_t pe = *(uint32_t *)(d + 0x3C);
        *(uint16_t *)(d + pe + 24 + 70) &= (uint16_t) ~(0x40 | 0x20);
        f = fopen(child, "wb");
        if (!f || fwrite(d, 1, got, f) != got) return printf("  cannot write %s\n", child), 1;
        fclose(f);
        free(d);
    }
    SetEnvironmentVariableA("PFILL_CHILD", "1");
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(child, GetCommandLineA(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi))
        return printf("  CreateProcess failed (%lu)\n", GetLastError()), 1;
    void *r = VirtualAllocEx(pi.hProcess, (void *)0x400000, WOW_IMAGE, MEM_RESERVE, PAGE_NOACCESS);
    if (r != (void *)0x400000) printf("  (could not reserve 0x400000 in the child: %lu)\n", GetLastError());
    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    return (int)code;
}

static bool mapWow() {
    const char *path = getenv("WOW_EXE") ? getenv("WOW_EXE") : "D:/OctoWoW/WoW.exe";
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc(size);
    if (fread(d, 1, size, f) != (size_t)size) return fclose(f), false;
    fclose(f);
    uint32_t pe = *(uint32_t *)(d + 0x3C);
    uint16_t ns = *(uint16_t *)(d + pe + 6), osz = *(uint16_t *)(d + pe + 20);
    uint32_t base = *(uint32_t *)(d + pe + 24 + 28), img = *(uint32_t *)(d + pe + 24 + 56);
    uint32_t hdr = *(uint32_t *)(d + pe + 24 + 60);
    if (base != 0x400000) return printf("  WoW.exe base %08X\n", base), false;
    VirtualFree((void *)0x400000, 0, MEM_RELEASE); // the parent's reservation, now that the file is read
    uint8_t *m = (uint8_t *)VirtualAlloc((void *)0x400000, img, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (m != (uint8_t *)0x400000) {
        printf("  could not reserve 0x400000..+%X (got %p, error %lu); in use:\n", img, (void *)m, GetLastError());
        MEMORY_BASIC_INFORMATION mb;
        for (char *a = (char *)0x400000; a < (char *)0x400000 + img; a += mb.RegionSize)
            if (VirtualQuery(a, &mb, sizeof mb) && mb.State != MEM_FREE)
                printf("    %p +%lX state %lX type %lX\n", mb.BaseAddress, mb.RegionSize, mb.State, mb.Type);
        return false;
    }
    memcpy(m, d, hdr);
    uint8_t *st = d + pe + 24 + osz;
    for (int i = 0; i < ns; i++) {
        uint32_t vs = *(uint32_t *)(st + 40 * i + 8), va = *(uint32_t *)(st + 40 * i + 12);
        uint32_t rs = *(uint32_t *)(st + 40 * i + 16), rp = *(uint32_t *)(st + 40 * i + 20);
        memcpy(m + va, d + rp, rs < vs || !vs ? rs : vs);
    }
    free(d);
    return true;
}

// --- Random state ------------------------------------------------------------------------

static uint32_t g_rng = 12345;
static uint32_t rnd() {
    g_rng ^= g_rng << 13, g_rng ^= g_rng >> 17, g_rng ^= g_rng << 5;
    return g_rng;
}
static float rf(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xFFFFFF) / 16777216.0f; }
static bool chance(int pct) { return (int)(rnd() % 100) < pct; }

static void setu(uintptr_t a, uint32_t v) { memcpy((void *)a, &v, 4); }
static void ef(uint8_t *e, uint32_t off, float v) { memcpy(e + off, &v, 4); }
static void eu(uint8_t *e, uint32_t off, uint32_t v) { memcpy(e + off, &v, 4); }

constexpr uint32_t MAXP = 5000;
constexpr uint32_t VSTRIDE = 36; // pos 12, normal 12, colour 4, uv 8
struct World {
    uint8_t *emitter;       // 0x400 bytes
    uint8_t *particles;     // MAXP * 64
    uint32_t *idx;          // MAXP
    uint8_t *verts;         // MAXP * 8 * VSTRIDE
    uint8_t normalDummy[16];
    uint8_t gxdev[0x300];
    pfill::Key *heapData;
};
static World W;

static void setupGlobals() {
    W.heapData = (pfill::Key *)VirtualAlloc(nullptr, 0x10000 * 8, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    setu(pfill::G_HEAPDATA, (uint32_t)(uintptr_t)W.heapData);
    setu(pfill::G_HEAP + 0x18, 0x10000); // capacity: the client never reallocates (Storm is not here)
    setu(pfill::G_HEAP + 0x14, 0x100);
    setu(pfill::G_HEAPCOUNT, 1);
    setu(pfill::G_GXDEV, (uint32_t)(uintptr_t)W.gxdev);
    W.emitter = (uint8_t *)VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    W.particles = (uint8_t *)VirtualAlloc(nullptr, MAXP * 64, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    W.idx = (uint32_t *)VirtualAlloc(nullptr, MAXP * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    W.verts = (uint8_t *)VirtualAlloc(nullptr, MAXP * 8 * VSTRIDE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}
struct Snap;
static void allocSnap(Snap &s);

static void randomView() {
    float *m = (float *)pfill::G_VIEW;
    for (int i = 0; i < 16; i++) m[i] = rf(-1.5f, 1.5f);
    m[3] = m[7] = m[11] = 0, m[15] = 1;
    m[12] = rf(-50, 50), m[13] = rf(-50, 50), m[14] = rf(-200, 50);
    float *c = (float *)pfill::G_CORNERS;
    for (int i = 0; i < 12; i++) c[i] = rf(-1, 1);
    float *n = (float *)pfill::G_NORMAL;
    for (int i = 0; i < 3; i++) n[i] = rf(-1, 1);
    float *t = (float *)pfill::G_THIN;
    for (int i = 0; i < 128; i++) t[i] = rf(0, 1);
}

struct Case {
    uint32_t n, flags;
    bool big, ties, nan, spin, gl, pow, normals;
    float thin, sizevar;
};

static void randomEmitter(const Case &c) {
    uint8_t *e = W.emitter;
    memset(e, 0, 0x400);
    uint32_t vpp = ((c.flags & 4) ? 4 : 0) + ((c.flags & 8) ? 4 : 0);
    if (!vpp) vpp = 4;
    eu(e, 0x9C, vpp);
    eu(e, 0x1AC, c.flags);
    eu(e, 0x28, c.big);
    eu(e, c.big ? 0x4C : 0x3C, (uint32_t)(uintptr_t)W.particles);
    eu(e, 0x5C, (uint32_t)(uintptr_t)W.idx);
    eu(e, 0x64, c.n);
    eu(e, 0x0C, 1 + rnd() % 3);
    eu(e, 0x19C, 1u << (rnd() % 4));
    ef(e, 0x10, rf(0.05f, 1)), ef(e, 0x14, rf(0.05f, 1));
    ef(e, 0xB4, rf(0, 3));
    ef(e, 0x18C, c.spin ? rf(-4, 4) : 0.0f);
    ef(e, 0x1A8, rf(0, 1));
    ef(e, 0x1B0, rf(0, 300));
    ef(e, 0x1B4, c.thin);
    ef(e, 0x1B8, rf(0.5f, 1.5f));
    ef(e, 0x1C0, c.sizevar);
    ef(e, 0x264, rf(0.2f, 3));
    float ax[3] = {rf(-1, 1), rf(-1, 1), rf(-1, 1)};
    float l = sqrtf(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
    for (int i = 0; i < 3; i++) ef(e, 0x284 + 4 * i, ax[i] / l);
    for (int k = 0; k < 2; k++) {
        uint8_t *tr = e + 0xBC + 0x60 * k;
        for (int i = 0; i < 4; i++) tr[i] = (uint8_t)rnd();
        for (int i = 0; i < 4; i++) eu(tr, 4 + 4 * i, (uint32_t)((int)(rnd() % 600) - 300));
        eu(tr, 0x14, rnd() % 32), eu(tr, 0x18, (uint32_t)((int)(rnd() % 64) - 16));
        eu(tr, 0x1C, rnd() % 32), eu(tr, 0x20, (uint32_t)((int)(rnd() % 64) - 16));
        ef(tr, 0x24, rf(0.1f, 2)), ef(tr, 0x28, rf(-1, 1));
        ef(tr, 0x2C, rf(0, 0.5f)), ef(tr, 0x30, rf(0.2f, 2));
        ef(tr, 0x50, c.pow && chance(50) ? rf(0.5f, 3) : 1.0f);
    }
    const uint32_t stride = c.big ? 64 : 32;
    memset(W.particles, 0, MAXP * 64);
    for (uint32_t i = 0; i < c.n; i++) {
        uint8_t *p = W.particles + i * stride;
        for (int j = 0; j < 3; j++) ef(p, 4 * j, rf(-20, 20));
        if (c.ties && i > 0 && chance(30)) memcpy(p, W.particles + (rnd() % i) * stride, 12);
        if (c.nan && chance(5)) ef(p, 4 * (rnd() % 3), NAN);
        p[0xC] = (uint8_t)(rnd() & 1);
        for (int j = 0; j < 3; j++) ef(p, 0x10 + 4 * j, chance(5) ? 0.0f : rf(-5, 5));
        ef(p, 0x1C, rf(0, 3));
    }
    // live particles in some order (not all of the array)
    for (uint32_t i = 0; i < c.n; i++) W.idx[i] = i;
    for (uint32_t i = c.n; i > 1; i--) {
        uint32_t j = rnd() % i, t = W.idx[i - 1];
        W.idx[i - 1] = W.idx[j], W.idx[j] = t;
    }
    uint32_t pops = 0x4000 / vpp;
    setu(pfill::G_POPS, pops < c.n ? pops : c.n);
    *(uint32_t *)(W.gxdev + 0x258) = c.gl ? 1 : 0;
}

static void initCtx(pfill::VertCtx &x, bool normals) {
    x.ptr[0] = W.verts;
    x.ptr[1] = normals ? W.verts + 12 : W.normalDummy;
    x.ptr[2] = W.verts + 24;
    x.ptr[3] = W.verts + 28;
    x.stride[0] = x.stride[2] = x.stride[3] = VSTRIDE;
    x.stride[1] = normals ? VSTRIDE : 0;
    x.count = 0;
}

// Saved state for one comparison.
struct Snap {
    uint8_t *verts;
    uint8_t emitter[0x400];
    uint8_t dummy[16];
    pfill::VertCtx ctx;
    uint32_t heapCount;
};
static void allocSnap(Snap &s) {
    s.verts = (uint8_t *)VirtualAlloc(nullptr, (MAXP * 8 + 8) * VSTRIDE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}
static void snap(Snap &s, const pfill::VertCtx &x, uint32_t nverts) {
    memcpy(s.verts, W.verts, nverts * VSTRIDE);
    memcpy(s.emitter, W.emitter, 0x400);
    memcpy(s.dummy, W.normalDummy, 16);
    s.ctx = x;
    s.heapCount = *(uint32_t *)pfill::G_HEAPCOUNT;
}
static void restore(const Snap &s, pfill::VertCtx &x, uint32_t nverts) {
    memcpy(W.verts, s.verts, nverts * VSTRIDE);
    memcpy(W.emitter, s.emitter, 0x400);
    memcpy(W.normalDummy, s.dummy, 16);
    x = s.ctx;
    setu(pfill::G_HEAPCOUNT, s.heapCount);
}

static pfill::Scratch g_scratch;
static pfill::Stats g_stats;
static const pfill::FillFn k_client = (pfill::FillFn)pfill::ADDR_FILL;

static void runPort(pfill::VertCtx *x) { pfill::fill(W.emitter, x, k_client, g_scratch, g_stats); }

// Runs both on one case; returns true when every byte matches.
static Snap g_in, g_ref;
static bool compareCase(const Case &c, char *why, size_t whyLen) {
    randomEmitter(c);
    const uint32_t nverts = c.n * 8 + 8;
    memset(W.verts, 0xA5, nverts * VSTRIDE);
    memset(W.normalDummy, 0x5A, 16);
    pfill::VertCtx x;
    initCtx(x, c.normals);
    snap(g_in, x, nverts);
    k_client(W.emitter, 0, &x);
    snap(g_ref, x, nverts);
    restore(g_in, x, nverts);
    runPort(&x);
    if (memcmp(&x, &g_ref.ctx, sizeof x)) {
        snprintf(why, whyLen, "context: count %u vs client %u", x.count, g_ref.ctx.count);
        return false;
    }
    for (uint32_t i = 0; i < nverts * VSTRIDE; i++)
        if (W.verts[i] != g_ref.verts[i]) {
            uint32_t v = i / VSTRIDE, o = i % VSTRIDE;
            float a, b;
            memcpy(&a, W.verts + v * VSTRIDE + (o & ~3u), 4), memcpy(&b, g_ref.verts + v * VSTRIDE + (o & ~3u), 4);
            snprintf(why, whyLen, "vertex %u byte %u: %.9g vs client %.9g", v, o, a, b);
            return false;
        }
    if (memcmp(W.emitter, g_ref.emitter, 0x400)) return snprintf(why, whyLen, "emitter"), false;
    if (memcmp(W.normalDummy, g_ref.dummy, 16)) return snprintf(why, whyLen, "normal dummy"), false;
    if (*(uint32_t *)pfill::G_HEAPCOUNT != g_ref.heapCount) return snprintf(why, whyLen, "heap count"), false;
    return true;
}

static Case randomCase() {
    Case c;
    c.n = chance(10) ? 0 : (chance(70) ? 1 + rnd() % 40 : 1 + rnd() % 400);
    c.flags = 0;
    if (chance(60)) c.flags |= 0x10;
    if (chance(85)) c.flags |= 4;
    if (chance(35)) c.flags |= 8;
    if (chance(50)) c.flags |= 0x2000;
    if (chance(30)) c.flags |= 0x8000;
    if (chance(30)) c.flags |= 0x10000;
    if (chance(30)) c.flags |= 0x200;
    c.big = chance(30);
    c.ties = chance(25);
    c.nan = chance(5);
    c.spin = chance(35);
    c.gl = chance(20);
    c.pow = chance(15);
    c.normals = chance(60);
    c.thin = chance(30) ? rf(0, 1) : rf(1, 2);
    c.sizevar = chance(40) ? rf(0, 1) : 0.0f;
    return c;
}

// The x87 control word the client runs at.
static void setCw(unsigned cw) {
    unsigned short w = (unsigned short)cw;
    __asm__ volatile("fldcw %0" ::"m"(w));
}

static double now() {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t), QueryPerformanceFrequency(&f);
    return (double)t.QuadPart / (double)f.QuadPart;
}

static LONG WINAPI onException(EXCEPTION_POINTERS *x) {
        printf("  exception %08lX at %08lX (address %08lX)\n", x->ExceptionRecord->ExceptionCode,
               (unsigned long)x->ContextRecord->Eip,
               (unsigned long)(x->ExceptionRecord->NumberParameters > 1 ? x->ExceptionRecord->ExceptionInformation[1]
                                                                        : 0));
        ExitProcess(3);
}

int main(int argc, char **argv) {
    if (!getenv("PFILL_CHILD")) {
        fflush(stdout);
        return runAsChild();
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(1, &onException);
    printf("particlefill: the port of 0x7B3A10 / 0x7B2A50 against the client's code\n");
    if (!mapWow()) {
        printf("  WoW.exe not mapped: nothing to compare against (skipped)\n");
        return 0;
    }
    setCw(0x027F);
    // the code the port mirrors and the constants it reads
    check("0x7B3A10 starts as expected (push ebp; mov ebp,esp; sub esp,0x20)",
          !memcmp((void *)0x7B3A10, "\x55\x8B\xEC\x83\xEC\x20", 6));
    check("constants 1, 0, 255, 512, 0.99, 0.005",
          *(float *)pfill::C_ONE == 1.0f && *(float *)pfill::C_ZERO == 0.0f && *(float *)pfill::C_255 == 255.0f &&
              *(float *)pfill::C_512 == 512.0f && *(float *)pfill::C_099 == 0.99f &&
              *(float *)pfill::C_0005 == 0.005f);
    {
        char line[120];
        snprintf(line, sizeof line, "fingerprint of the mirrored code and data = k_fingerprint (%08X)",
                 pfill::fingerprint());
        check(line, pfill::fingerprint() == pfill::k_fingerprint);
        const uint32_t h0 = pfill::fnv(2166136261u, pfill::k_xform[0]), h1 = pfill::fnv(2166136261u, pfill::k_xform[1]);
        snprintf(line, sizeof line, "transforms 0x7BCA80 / 0x7BCB40 = the client's (%08X, %08X)", h0, h1);
        check(line, h0 == pfill::k_xformHash[0] && h1 == pfill::k_xformHash[1] &&
                        pfill::xformState() == pfill::XFORM_CLIENT);
    }
    setupGlobals();
    allocSnap(g_in), allocSnap(g_ref);

    // 1. Random cases.
    int iters = argc > 1 ? atoi(argv[1]) : 20000;
    int bad = 0, done = 0;
    uint32_t heapRuns0 = 0;
    char why[200];
    for (int i = 0; i < iters; i++) {
        if (i % 50 == 0) randomView();
        Case c = randomCase();
        if (!compareCase(c, why, sizeof why)) {
            if (bad < 8)
                printf("  case %d: n %u flags %05X big %d ties %d nan %d spin %d gl %d pow %d: %s\n", i, c.n, c.flags,
                       c.big, c.ties, c.nan, c.spin, c.gl, c.pow, why);
            bad++;
        }
        done++;
    }
    heapRuns0 = g_stats.heapRuns;
    char line[160];
    snprintf(line, sizeof line, "%d random emitters byte-identical to the client (%u with equal depths/NaN)", done,
             heapRuns0);
    check(line, bad == 0);

    // 1b. The same with the transforms called (as when another DLL replaced them).
    {
        pfill::g_callXform = true;
        int bad2 = 0;
        for (int i = 0; i < iters / 4; i++) {
            if (i % 50 == 0) randomView();
            Case c = randomCase();
            bad2 += !compareCase(c, why, sizeof why);
        }
        pfill::g_callXform = false;
        snprintf(line, sizeof line, "%d emitters with 0x7BCA80 / 0x7BCB40 called: byte-identical", iters / 4);
        check(line, bad2 == 0);
    }

    // 2. Targeted: equal depths everywhere (one position), sorted; NaN everywhere.
    {
        bool ok = true;
        for (int i = 0; i < 200 && ok; i++) {
            Case c = randomCase();
            c.flags |= 0x10 | 4;
            c.n = 2 + rnd() % 60;
            c.ties = true;
            randomEmitter(c);
            ok = compareCase(c, why, sizeof why);
        }
        check("emitters with many equal depths (heap order of ties)", ok);
    }
    // 3. Fallback: fewer pops than particles (client leaves the rest in its heap).
    {
        Case c = randomCase();
        c.flags = 0x10 | 4;
        c.n = 4200; // 0x4000 / 4 = 4096 pops
        uint32_t fb = g_stats.fallback;
        bool ok = compareCase(c, why, sizeof why);
        // the client left 104 keys in the heap: put it back for the next tests
        setu(pfill::G_HEAPCOUNT, 1);
        check("more particles than pops: the client's function runs (fallback)", ok && g_stats.fallback == fb + 1);
    }

    // 4. Timing on typical emitters (sort + head quads, the raid's common case).
    printf("  timing (us per emitter, client vs port):\n");
    static const char *k_vname[6] = {"sorted, head",   "sorted, head, axis", "sorted, head + tail",
                                     "unsorted, head", "sorted, no quads",   "unsorted, no quads"};
    const uint32_t sizes[] = {4, 8, 16, 32, 64};
    for (uint32_t n : sizes) {
        const int nvar = getenv("PFILL_PROFILE") ? 6 : 3;
        for (int variant = 0; variant < nvar; variant++) {
            static const uint32_t k_vf[6] = {0x10 | 4, 0x10 | 4 | 0x2000, 0x10 | 4 | 8, 4, 0x10, 0};
            Case c = {};
            c.n = n;
            c.flags = k_vf[variant];
            c.thin = 1.5f;
            c.normals = true;
            randomEmitter(c);
            pfill::VertCtx x;
            const int reps = 20000;
            double best[2] = {1e9, 1e9};
            for (int round = 0; round < 5; round++) {
                for (int which = 0; which < 2; which++) {
                    double t0 = now();
                    for (int r = 0; r < reps; r++) {
                        initCtx(x, true);
                        if (which == 0) k_client(W.emitter, 0, &x);
                        else runPort(&x);
                    }
                    double us = (now() - t0) * 1e6 / reps;
                    if (us < best[which]) best[which] = us;
                }
            }
            printf("    n %3u %-22s client %6.3f  port %6.3f  (%.2fx)\n", n,
                   k_vname[variant],
                   best[0], best[1], best[0] / best[1]);
        }
    }

    printf(g_failures ? "particlefill: %d FAILED\n" : "particlefill: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
