// Test for the site timer (src/modules/sitetimer.cpp, 0.9.16 world render
// counters): real `call rel32` sites in executable memory, redirected to the
// thunks with callsite_core.h, for callees of every calling convention the
// client uses (stdcall/thiscall with stack arguments, fastcall, cdecl), x87
// and 64-bit results, nesting past the shadow stack, and another thread.
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "../src/modules/callsite_core.h"
#include "../src/modules/sitetimer.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static int g_done_calls[sitetimer::SLOTS];
static int64_t g_done_ticks[sitetimer::SLOTS];
static void onDone(int slot, int64_t ticks) {
    g_done_calls[slot]++;
    g_done_ticks[slot] += ticks;
}

// --- Callees ---------------------------------------------------------------------
static uint32_t __stdcall sumStd(uint32_t a, uint32_t b, uint32_t c) { return a + 10 * b + 100 * c; }
static uint32_t __fastcall fast(uint32_t c, uint32_t d, uint32_t s) { return c + 2 * d + 3 * s; }
static uint32_t __cdecl cdeclFn(uint32_t a, uint32_t b) { return a * b; }
static double __cdecl x87() {
    volatile double v = 2.5;
    return v * 3;
}
static uint64_t __cdecl wide() { return 0x1122334455667788ull; }

// --- Executable callers -------------------------------------------------------------
static uint8_t *g_code;
static size_t g_used;

struct Site {
    void *fn;      // the caller stub
    uintptr_t at;  // its E8
};

static uint8_t *emitBegin() { return g_code + g_used; }
static void emitCall(uint8_t *&p, Site &s, void *target) {
    s.at = (uintptr_t)p;
    *p++ = 0xE8;
    int32_t rel = (int32_t)((uintptr_t)target - ((uintptr_t)p + 4));
    memcpy(p, &rel, 4);
    p += 4;
}
static void emitPush(uint8_t *&p, uint32_t v) {
    *p++ = 0x68;
    memcpy(p, &v, 4);
    p += 4;
}
static Site emitDone(uint8_t *start, uint8_t *p, Site s) {
    g_used = (size_t)(p - g_code + 15) & ~(size_t)15;
    s.fn = start;
    return s;
}

static Site makeStd() { // push 3; push 2; push 1; call sumStd; ret
    Site s{};
    uint8_t *start = emitBegin(), *p = start;
    emitPush(p, 3), emitPush(p, 2), emitPush(p, 1);
    emitCall(p, s, (void *)&sumStd);
    *p++ = 0xC3;
    return emitDone(start, p, s);
}
static Site makeFast() { // mov ecx,7; mov edx,5; push 4; call fast; ret
    Site s{};
    uint8_t *start = emitBegin(), *p = start;
    *p++ = 0xB9, memcpy(p, "\x07\0\0\0", 4), p += 4;
    *p++ = 0xBA, memcpy(p, "\x05\0\0\0", 4), p += 4;
    emitPush(p, 4);
    emitCall(p, s, (void *)&fast);
    *p++ = 0xC3;
    return emitDone(start, p, s);
}
static Site makeCdecl() { // push 6; push 7; call cdeclFn; add esp,8; ret
    Site s{};
    uint8_t *start = emitBegin(), *p = start;
    emitPush(p, 6), emitPush(p, 7);
    emitCall(p, s, (void *)&cdeclFn);
    *p++ = 0x83, *p++ = 0xC4, *p++ = 0x08;
    *p++ = 0xC3;
    return emitDone(start, p, s);
}
static Site makePlain(void *target) { // call target; ret
    Site s{};
    uint8_t *start = emitBegin(), *p = start;
    emitCall(p, s, target);
    *p++ = 0xC3;
    return emitDone(start, p, s);
}
// Callee-saved registers across the site: mov ebx/esi/edi, call, compare, setz al.
static Site makeRegs(void *target) {
    Site s{};
    uint8_t *start = emitBegin(), *p = start;
    const uint8_t pre[] = {0x53, 0x56, 0x57,                         // push ebx, esi, edi
                           0xBB, 0x11, 0x11, 0x11, 0x11,             // mov ebx,0x11111111
                           0xBE, 0x22, 0x22, 0x22, 0x22,             // mov esi,0x22222222
                           0xBF, 0x33, 0x33, 0x33, 0x33};            // mov edi,0x33333333
    memcpy(p, pre, sizeof pre), p += sizeof pre;
    emitCall(p, s, target);
    const uint8_t post[] = {0x31, 0xC0,                               // xor eax,eax
                            0x81, 0xFB, 0x11, 0x11, 0x11, 0x11, 0x75, 0x10, // cmp ebx; jne +16
                            0x81, 0xFE, 0x22, 0x22, 0x22, 0x22, 0x75, 0x08, // cmp esi; jne +8
                            0x81, 0xFF, 0x33, 0x33, 0x33, 0x33, 0x75, 0x00, // cmp edi; jne +0
                            0x0F, 0x94, 0xC0,                         // sete al (ZF from the last cmp)
                            0x5F, 0x5E, 0x5B, 0xC3};                  // pop edi, esi, ebx; ret
    memcpy(p, post, sizeof post), p += sizeof post;
    return emitDone(start, p, s);
}

static int g_slot_of_next;
static void hookSite(const Site &s, int slot) {
    uintptr_t target = callsite::callTarget((const uint8_t *)s.at, s.at), orig = 0;
    sitetimer::setTarget(slot, target);
    callsite::set((uint8_t *)s.at, s.at, true, target, sitetimer::thunk(slot), &orig,
                  [](uint8_t *p, const void *b, size_t n) { memcpy(p, b, n); });
    g_slot_of_next = slot;
}

// Recursion through a site: the callee calls its own caller stub again.
static Site g_rec;
static int g_rec_left;
static uint32_t __cdecl recurse() {
    if (g_rec_left-- <= 0) return 1;
    return ((uint32_t(__cdecl *)())g_rec.fn)() + 1;
}

// 1.2: another DLL that takes a call site back on every registration, as
// ClassicAPI 1.25's TakeAfterUpdate does on 0x765799 (FrameTick.cpp): it keeps
// what the call pointed to as "before", points the call at its hook, and the
// hook runs its subscribers then jumps to "before". Taken back after the site
// timer chained through it, its "before" is our thunk while our target is its
// hook: thunk -> hook -> thunk -> ... forever (the freeze of 14 Dec 2026).
// The hook here is `call subscriber; jmp eax`: subscriber() counts and returns
// "before", or the client's function after 50 loops so a failing test ends.
struct FakeDll {
    uintptr_t before;
    uintptr_t hook;
    int subs;         // subscriber runs
    bool escaped;     // looped 50 times
};
static FakeDll *g_fake;
static int g_client_calls;
static uint32_t __cdecl clientDrain() {
    g_client_calls++;
    return 0x77;
}
static uint32_t __cdecl fakeSubscriber() {
    FakeDll &f = *g_fake;
    if (++f.subs > 50) {
        f.escaped = true;
        return (uint32_t)(uintptr_t)&clientDrain;
    }
    return (uint32_t)f.before;
}
static uintptr_t makeFakeHook() {
    uint8_t *start = emitBegin(), *p = start;
    Site s{};
    emitCall(p, s, (void *)&fakeSubscriber);
    *p++ = 0xFF, *p++ = 0xE0; // jmp eax
    emitDone(start, p, s);
    return (uintptr_t)start;
}
static void fakeTake(FakeDll &f, const Site &site) { // TakeAfterUpdate
    uintptr_t current = callsite::callTarget((const uint8_t *)site.at, site.at);
    if (current == f.hook) return;
    f.before = current;
    int32_t rel = (int32_t)(f.hook - (site.at + 5));
    memcpy((uint8_t *)site.at + 1, &rel, 4);
}
// framestats' setWrSite for a "timed through" site (chain = true).
static void chainSite(const Site &site, int slot, uintptr_t client, bool guard) {
    if (guard) sitetimer::setSite(slot, (const uint8_t *)site.at, site.at, client);
    uintptr_t orig = 0;
    sitetimer::setTarget(slot, callsite::callTarget((const uint8_t *)site.at, site.at));
    callsite::set((uint8_t *)site.at, site.at, true, client, sitetimer::thunk(slot), &orig,
                  [](uint8_t *p, const void *b, size_t n) { memcpy(p, b, n); });
    sitetimer::setTarget(slot, orig);
}
// One call through the site: result, subscriber runs, client runs.
static bool oneCall(FakeDll &f, const Site &site, int subs, int client) {
    f.subs = 0, f.escaped = false, g_client_calls = 0;
    uint32_t r = ((uint32_t(__cdecl *)())site.fn)();
    return r == 0x77 && f.subs == subs && g_client_calls == client && !f.escaped && sitetimer::depth() == 0;
}
static void testRetakeCycle(int slot, bool timing_after) {
    printf(" retake cycle, slot %d, timing %s after the take back\n", slot, timing_after ? "on" : "off");
    FakeDll f{};
    f.hook = makeFakeHook();
    g_fake = &f;
    Site site = makePlain((void *)&clientDrain);
    const uint32_t cuts0 = sitetimer::cuts();
    sitetimer::setTiming(true);
    fakeTake(f, site); // glue screen: the DLL takes the call first
    check("DLL first: hook then client, once each", oneCall(f, site, 1, 1));
    chainSite(site, slot, (uintptr_t)&clientDrain, true); // second frame: we time through it
    check("chained: site -> thunk, target = the DLL's hook",
          callsite::callTarget((uint8_t *)site.at, site.at) == sitetimer::thunk(slot) && sitetimer::target(slot) == f.hook);
    g_done_calls[slot] = 0;
    check("chained: hook then client, once each, timed", oneCall(f, site, 1, 1) && g_done_calls[slot] == 1);
    fakeTake(f, site); // world entry: the DLL takes it back, "before" = our thunk
    check("taken back: site -> hook, its before = our thunk",
          callsite::callTarget((uint8_t *)site.at, site.at) == f.hook && f.before == sitetimer::thunk(slot));
    sitetimer::setTiming(timing_after);
    check("taken back: no loop, hook then client once each", oneCall(f, site, 1, 1));
    check("cut: target = the client, cutFrom = the hook, 1 cut",
          sitetimer::cut(slot) && sitetimer::target(slot) == (uintptr_t)&clientDrain && sitetimer::cutFrom(slot) == f.hook &&
              sitetimer::cuts() == cuts0 + 1);
    g_done_calls[slot] = 0;
    bool ok = true;
    for (int i = 0; i < 100; i++) ok &= oneCall(f, site, 1, 1);
    check("100 more calls: hook then client once each", ok && sitetimer::cuts() == cuts0 + 1);
    check(timing_after ? "100 more calls: timed (the client's part)" : "100 more calls: not timed",
          g_done_calls[slot] == (timing_after ? 100 : 0));
    fakeTake(f, site); // another registration: the site is its hook already
    check("another take: nothing changes", oneCall(f, site, 1, 1) && f.before == sitetimer::thunk(slot));
    sitetimer::setSite(slot, nullptr, 0, 0);
    sitetimer::setTiming(true);
}

static DWORD WINAPI otherThread(LPVOID p) {
    const Site *s = (const Site *)p;
    return ((uint32_t(__cdecl *)())s->fn)();
}

int main() {
    printf("test_sitetimer\n");
    g_code = (uint8_t *)VirtualAlloc(nullptr, 32768, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    check("code buffer", g_code != nullptr);
    if (!g_code) return 1;

    Site st = makeStd(), fa = makeFast(), cd = makeCdecl(), fl = makePlain((void *)&x87), wi = makePlain((void *)&wide);
    Site rg = makeRegs((void *)&wide);
    Site rgf = makeRegs((void *)&x87);
    g_rec = makePlain((void *)&recurse);

    // Untouched callers first.
    check("std caller before hooking", ((uint32_t(__cdecl *)())st.fn)() == 321);
    check("thunks distinct and non-null", sitetimer::thunk(0) && sitetimer::thunk(sitetimer::SLOTS - 1) &&
                                              sitetimer::thunk(0) != sitetimer::thunk(1) && !sitetimer::thunk(sitetimer::SLOTS));

    sitetimer::setDone(&onDone);
    sitetimer::setThread(GetCurrentThreadId());
    hookSite(st, 0), hookSite(fa, 1), hookSite(cd, 2), hookSite(fl, 3), hookSite(wi, 4), hookSite(rg, 5),
        hookSite(rgf, 6), hookSite(g_rec, 7);
    check("site now calls the thunk", callsite::callTarget((uint8_t *)st.at, st.at) == sitetimer::thunk(0));

    // Timing off: pass-through.
    check("off: stdcall result", ((uint32_t(__cdecl *)())st.fn)() == 321);
    check("off: nothing timed", g_done_calls[0] == 0 && sitetimer::depth() == 0);

    sitetimer::setTiming(true);
    bool ok = true;
    for (int i = 0; i < 1000; i++) ok &= ((uint32_t(__cdecl *)())st.fn)() == 321;
    check("stdcall (ret 12): 1000 calls, right result", ok);
    check("stdcall: 1000 timed", g_done_calls[0] == 1000 && g_done_ticks[0] >= 0);
    check("fastcall + stack arg: result", ((uint32_t(__cdecl *)())fa.fn)() == 7 + 10 + 12 && g_done_calls[1] == 1);
    check("cdecl (caller cleans): result", ((uint32_t(__cdecl *)())cd.fn)() == 42 && g_done_calls[2] == 1);
    double d = ((double(__cdecl *)())fl.fn)();
    check("x87 result in st0 survives the exit stub", d == 7.5 && g_done_calls[3] == 1);
    check("64-bit result in edx:eax", ((uint64_t(__cdecl *)())wi.fn)() == 0x1122334455667788ull && g_done_calls[4] == 1);
    check("ebx/esi/edi preserved (int callee)", (((uint32_t(__cdecl *)())rg.fn)() & 0xFF) == 1);
    check("ebx/esi/edi preserved (x87 callee)", (((uint32_t(__cdecl *)())rgf.fn)() & 0xFF) == 1);
    check("depth back to 0", sitetimer::depth() == 0);

    g_rec_left = 10;
    check("recursion 11 deep: result", ((uint32_t(__cdecl *)())g_rec.fn)() == 11);
    check("recursion: 11 timed, depth 0", g_done_calls[7] == 11 && sitetimer::depth() == 0);
    g_rec_left = 100;
    g_done_calls[7] = 0;
    check("recursion 101 deep (past the shadow stack): result", ((uint32_t(__cdecl *)())g_rec.fn)() == 101);
    check("recursion: 64 timed, the rest passed through", g_done_calls[7] == sitetimer::DEPTH && sitetimer::depth() == 0);

    int before = g_done_calls[0];
    HANDLE h = CreateThread(nullptr, 0, &otherThread, &st, 0, nullptr);
    WaitForSingleObject(h, INFINITE);
    DWORD rc = 0;
    GetExitCodeThread(h, &rc);
    CloseHandle(h);
    check("other thread: right result, not timed", rc == 321 && g_done_calls[0] == before);

    // Switch the site back while timing: client bytes, no more timing.
    uintptr_t orig = (uintptr_t)&sumStd;
    callsite::set((uint8_t *)st.at, st.at, false, (uintptr_t)&sumStd, sitetimer::thunk(0), &orig,
                  [](uint8_t *p, const void *b, size_t n) { memcpy(p, b, n); });
    check("off: call points to the callee again", callsite::callTarget((uint8_t *)st.at, st.at) == (uintptr_t)&sumStd);
    check("off: result, not timed", ((uint32_t(__cdecl *)())st.fn)() == 321 && g_done_calls[0] == before);

    // 1.2: a DLL taking the call back after we chained through it.
    {
        printf(" retake cycle without the guard (the 1.1 freeze, cut after 50 loops)\n");
        FakeDll f{};
        f.hook = makeFakeHook();
        g_fake = &f;
        Site site = makePlain((void *)&clientDrain);
        fakeTake(f, site);
        chainSite(site, 9, (uintptr_t)&clientDrain, false);
        fakeTake(f, site);
        f.subs = 0, f.escaped = false;
        ((uint32_t(__cdecl *)())site.fn)();
        check("without the guard: thunk -> hook -> thunk loops", f.escaped && sitetimer::depth() == 0);
    }
    testRetakeCycle(10, true);
    testRetakeCycle(11, false);
    {
        // A chained site whose DLL never takes it back is never cut.
        FakeDll f{};
        f.hook = makeFakeHook();
        g_fake = &f;
        Site site = makePlain((void *)&clientDrain);
        fakeTake(f, site);
        chainSite(site, 12, (uintptr_t)&clientDrain, true);
        bool ok = true;
        for (int i = 0; i < 10; i++) ok &= oneCall(f, site, 1, 1);
        check("chained, never taken back: not cut, target stays the hook",
              ok && !sitetimer::cut(12) && sitetimer::target(12) == f.hook);
        sitetimer::setSite(12, nullptr, 0, 0);
    }

    // Every slot (0.9.16 crash: thunks 8..39 pushed 10-17/20-27/30-37, so slot
    // 29 entered as 35, whose target was 0, and jumped to address 0). One site
    // per slot calling its own `mov eax, 1000+i; ret`: each result and each
    // slot's done count must be its own.
    for (int i = 0; i < sitetimer::SLOTS; i++) g_done_calls[i] = 0;
    bool every = true, counted = true;
    for (int i = 0; i < sitetimer::SLOTS; i++) {
        uint8_t *t = emitBegin(), *p = t;
        uint32_t v = 1000 + (uint32_t)i;
        *p++ = 0xB8, memcpy(p, &v, 4), p += 4, *p++ = 0xC3; // mov eax, v; ret
        emitDone(t, p, Site{});
        Site s = makePlain(t);
        hookSite(s, i);
        every &= callsite::callTarget((uint8_t *)s.at, s.at) == sitetimer::thunk(i) &&
                 ((uint32_t(__cdecl *)())s.fn)() == v;
        counted &= g_done_calls[i] == 1;
    }
    check("all 160 slots: each thunk calls its own target", every);
    check("all 160 slots: each timed call reported on its own slot", counted && sitetimer::depth() == 0);

    printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "all passed", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
