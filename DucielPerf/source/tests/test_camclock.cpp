// Tests for the camera's clock in and after a watch replay (src/modules/camclock_core.h),
// around the client's own camera code: WoW.exe (WOW_EXE or D:/OctoWoW/WoW.exe) is mapped at
// its base 0x400000 (this program is linked at another base) and the zoom (0x50FC60 in,
// 0x50FCD0 out, 0x5112D0 the movement step) and the easing (0x512200 start, 0x50F160 step) run
// from the mapped image on a camera object of our own.
//
// The game is modelled by two clocks: the PC's, and the client's (OsGetAsyncTimeMs), which
// follows the replay. A wheel notch is stamped with the client's clock, as its input event is.
// Each scenario is also run as up to 1.1 (the PC's time given to the camera), to show the bug:
// after pauses one notch went to first person or to the maximum distance.
//
// Without WoW.exe the test says so and passes.
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/camclock_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-78s %s\n", what, ok ? "ok" : "FAIL");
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
    SetEnvironmentVariableA("CAMCLOCK_CHILD", "1");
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

// --- The client's camera -------------------------------------------------------------------

using namespace netrec::camstate; // rdu, wru, rdf, wrf, EASES
typedef void(__thiscall *ZoomFn)(void *cam, float yards, uint32_t event_ms);
typedef void(__thiscall *StepFn)(void *cam, uint32_t now);
typedef int(__thiscall *EaseDistFn)(void *cam, float target, float seconds, uint32_t start);
typedef void(__thiscall *EaseStepFn)(void *cam, void *unit, uint32_t now);
static const ZoomFn zoomIn = (ZoomFn)0x50FC60, zoomOut = (ZoomFn)0x50FCD0;
static const StepFn moveStep = (StepFn)0x5112D0;
static const EaseDistFn easeDist = (EaseDistFn)0x512200;
static const EaseStepFn easeStep = (EaseStepFn)0x50F160;

constexpr float SPEED = 8.33f, DIST_MAX = 50.0f; // yd/s (cameraDistanceMoveSpeed), yards
static uint8_t g_cvar[3][0x40];
static void setupCvars() {
    const uint32_t ptr[3] = {0xBE0FBC, 0xBE0FE0, 0xBE0E6C}; // move speed, distance max, its factor
    const float v[3] = {SPEED, DIST_MAX, 1.0f};
    for (int i = 0; i < 3; i++) {
        memcpy(g_cvar[i] + 0x24, &v[i], 4);
        *(uint32_t *)(uintptr_t)ptr[i] = (uint32_t)(uintptr_t)g_cvar[i];
    }
}

struct Game {
    bool fixed;                 // the camera's own clock; else the PC's, as up to 1.1
    uint8_t cam[0x268];
    camclock::Clock cc;
    double pc, client, rate;    // ms; rate: the client's clock against the PC's

    Game(bool f) : fixed(f), pc(5000000), client(5000000), rate(1) {
        memset(cam, 0, sizeof cam);
        memset(&cc, 0, sizeof cc);
        setDist(15);
    }
    void setDist(float d) { wrf(cam, valueOffset(DIST), d), wrf(cam, 0x198, d); }
    float dist() const { return rdf(cam, valueOffset(DIST)); }
    uint32_t P() const { return (uint32_t)(int64_t)pc; }
    uint32_t C() const { return (uint32_t)(int64_t)client; }
    void pass(double ms) { pc += ms, client += ms * rate; }
    // One frame: time goes by (an input event in its middle when given), then the camera update.
    template <class F> void frame(double ms, F event) {
        pass(ms / 2);
        event();
        pass(ms / 2);
        if (fixed) cc.begin(cam, C(), P());
        uint32_t now = fixed ? cc.now(P()) : P();
        if (rdu(cam, camclock::MOVE_FLAGS)) moveStep(cam, now); // 0x50EA38
        easeStep(cam, nullptr, now);
        if (fixed) cc.end(cam, C(), P());
    }
    void run(double ms, double dt = 7) {
        for (double t = 0; t < ms; t += dt) frame(dt, [] {});
    }
    // One notch and what follows for 600 ms of PC time: how far the distance went.
    float notch(bool out, double dt = 7) {
        float d = dist();
        frame(dt, [&] { (out ? zoomOut : zoomIn)(cam, 1.0f, C()); });
        run(600, dt);
        return dist() - d;
    }
};

static bool close(float a, float b, float tol) { return fabsf(a - b) <= tol; }
// A notch is 1 yard; the movement's first and last frames round it to the frame's length.
constexpr float TOL = 0.13f;

static bool notchesOk(Game &g, double dt = 7) {
    float a = g.notch(true, dt), b = g.notch(false, dt), c = g.notch(false, dt), d = g.notch(true, dt);
    bool ok = close(a, 1, TOL) && close(b, -1, TOL) && close(c, -1, TOL) && close(d, 1, TOL);
    if (!ok) printf("    notches: %+.2f %+.2f %+.2f %+.2f yd\n", a, b, c, d);
    return ok && !rdu(g.cam, camclock::MOVE_FLAGS);
}

static void pauseReplay(Game &g, double ms) { g.rate = 0, g.run(ms), g.rate = 1; }
static void seekAhead(Game &g, int frames, double step_ms) { // the client's clock jumps each frame
    for (int i = 0; i < frames; i++) g.client += step_ms, g.frame(100, [] {});
}

static void testClient() {
    Game live(true);
    live.run(100);
    check("live play: one notch = 1 yard, the movement ends", notchesOk(live));
    Game plain(false), own(true);
    float pd = 0;
    for (int i = 0; i < 400; i++) {
        auto ev = [&](Game &g) { if (i % 37 == 5) (i % 74 == 5 ? zoomOut : zoomIn)(g.cam, 2.0f, g.C()); };
        plain.frame(7, [&] { ev(plain); }), own.frame(7, [&] { ev(own); });
        if (memcmp(plain.cam, own.cam, sizeof plain.cam)) pd = 1;
    }
    check("both clocks together: the camera object is byte for byte the client's", pd == 0);
}

static void testBug() { // up to 1.1
    Game g(false);
    g.run(100);
    pauseReplay(g, 60000); // the client's clock 60 s behind, for the rest of the process
    float d = g.dist(), out = g.notch(true);
    check("1.1, after a 60 s pause: one notch out goes to the maximum distance", d < 20 && g.dist() == DIST_MAX && out > 30);
    g.notch(false);
    check("1.1, after a 60 s pause: one notch in goes to first person", g.dist() == 0);
    Game h(false);
    h.run(100);
    seekAhead(h, 10, 6000);
    check("1.1, after a seek of 60 s: one notch does nothing", h.notch(true) == 0);
}

static void testReplay() {
    struct Case {
        const char *name;
        void (*play)(Game &);
    } const cases[] = {
        {"a 60 s pause", [](Game &g) { pauseReplay(g, 60000); }},
        {"a 1 s pause", [](Game &g) { pauseReplay(g, 1000); }},
        {"x4 for 30 s", [](Game &g) { g.rate = 4, g.run(30000); }},
        {"x0.5 for 30 s", [](Game &g) { g.rate = 0.5, g.run(30000); }},
        {"a seek of 10 minutes", [](Game &g) { seekAhead(g, 40, 15000); }},
        {"a rewind (map load with no camera update for 8 s)", [](Game &g) { pauseReplay(g, 500), g.pass(8000); }},
        {"a pause, a seek, x2 and a pause", [](Game &g) {
             pauseReplay(g, 5000), seekAhead(g, 5, 3000), g.rate = 2, g.run(3000), pauseReplay(g, 9000);
         }},
    };
    char line[120];
    for (const Case &c : cases) {
        Game g(true);
        g.run(100);
        c.play(g);
        snprintf(line, sizeof line, "after %s: one notch = 1 yard", c.name);
        g.rate = 1;
        check(line, notchesOk(g));
        // Left with that state still on (paused, x4...) and a zoom under way: live play goes on from there.
        Game h(true);
        h.run(100);
        h.frame(7, [&] { zoomOut(h.cam, 4.0f, h.C()); });
        c.play(h);
        h.rate = 1;
        h.run(1000);
        snprintf(line, sizeof line, "  a zoom under way when it started ends where it should (19 yd: %.2f)", h.dist());
        check(line, close(h.dist(), 19, 2 * TOL) && !rdu(h.cam, camclock::MOVE_FLAGS));
    }
    const double rates[] = {0, 0.5, 1, 2, 4};
    for (double r : rates) {
        Game g(true);
        g.run(100);
        g.rate = r;
        g.run(3000);
        snprintf(line, sizeof line, "during the replay at x%g%s: one notch = 1 yard", r, r ? "" : " (paused)");
        check(line, notchesOk(g));
    }
    Game s(true); // a notch in the middle of a seek's frames (the client's clock jumps 15 s each)
    s.run(100);
    s.frame(20, [&] { s.client += 15000, zoomOut(s.cam, 2.0f, s.C()), s.client += 15000; });
    for (int i = 0; i < 30; i++) s.client += 15000, s.frame(20, [] {});
    check("a notch during a seek: its 2 yards", close(s.dist(), 17, 0.35f));
    Game low(true); // 15 fps
    low.run(100, 66), pauseReplay(low, 30000);
    check("at 15 frames per second, after a pause: a notch stays within a frame's movement",
          fabsf(low.notch(true, 66) - 1) < 0.066f * SPEED + TOL);
}

static void testWrap() {
    Game g(true);
    g.pc = 4294967296.0 - 2000, g.client = g.pc; // the PC's clock wraps at 49.7 days
    g.run(100);
    pauseReplay(g, 5000);
    check("the PC's clock wraps during a pause: one notch = 1 yard", notchesOk(g));
}

static void testEase() {
    Game g(true);
    g.run(100);
    g.rate = 0;
    g.run(60000);
    g.frame(7, [&] { easeDist(g.cam, 25.0f, 0.5f, g.C()); });
    g.run(200);
    float mid = g.dist();
    check("an easing started while paused moves", mid > 16 && mid < 24);
    g.rate = 1; // the replay left in the middle of it
    g.run(600);
    check("  and ends at its target after the replay", close(g.dist(), 25, 0.01f) && !(rdu(g.cam, FLAGS) & EASE_FLAGS));
    Game b(false);
    b.run(100), pauseReplay(b, 60000);
    b.frame(7, [&] { easeDist(b.cam, 25.0f, 0.5f, b.C()); });
    check("  (1.1: no easing after a pause, the target at once)", b.dist() == 25);
}

static LONG WINAPI onException(EXCEPTION_POINTERS *x) {
        printf("  exception %08lX at %08lX (address %08lX)\n", x->ExceptionRecord->ExceptionCode,
               (unsigned long)x->ContextRecord->Eip,
               (unsigned long)(x->ExceptionRecord->NumberParameters > 1 ? x->ExceptionRecord->ExceptionInformation[1]
                                                                        : 0));
        ExitProcess(3);
}

int main() {
    if (!getenv("CAMCLOCK_CHILD")) {
        fflush(stdout);
        return runAsChild();
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(1, &onException);
    printf("camclock: the camera's clock in a replay, around the client's camera code\n");
    if (!mapWow()) {
        printf("  WoW.exe not mapped: nothing to run (skipped)\n");
        return 0;
    }
    unsigned short cw = 0x027F; // the client's FPU mode
    __asm__ volatile("fldcw %0" ::"m"(cw));
    check("the client's movement step is the expected code", !memcmp((void *)0x5112D0, "\x55\x8B\xEC\x83\xEC\x34", 6));
    setupCvars();
    testClient();
    testBug();
    testReplay();
    testWrap();
    testEase();
    printf(g_failures ? "camclock: %d FAILED\n" : "camclock: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
