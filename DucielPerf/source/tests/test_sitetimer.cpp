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

static DWORD WINAPI otherThread(LPVOID p) {
    const Site *s = (const Site *)p;
    return ((uint32_t(__cdecl *)())s->fn)();
}

int main() {
    printf("test_sitetimer\n");
    g_code = (uint8_t *)VirtualAlloc(nullptr, 16384, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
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
