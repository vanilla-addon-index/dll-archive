// Test for the call-site hooks (src/modules/callsite_core.h) used by the
// worldUpdate and chatBubbles (0.9.6-0.9.7: worldPlates) counters (0.9.7): byte checks and writes on a
// fake copy of the client's calls, then real execution of a patched call in
// executable memory (32-bit), alone and chained behind another DLL's redirect.
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "../src/modules/callsite_core.h"

static int g_failures, g_writes;

static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static void write(uint8_t *p, const void *b, size_t n) {
    g_writes++;
    memcpy(p, b, n);
}

// --- Real execution ----------------------------------------------------------------
typedef uint32_t(__fastcall *Fn)(uint32_t, int);
static uintptr_t g_orig;
static int g_detour_calls, g_other_calls;
static uintptr_t g_other_orig;

static uint32_t __fastcall detour(uint32_t ecx, int edx) {
    g_detour_calls++;
    return ((Fn)g_orig)(ecx, edx) + 1000;
}
static uint32_t __fastcall otherDll(uint32_t ecx, int edx) { // another DLL's redirect, calls what it replaced
    g_other_calls++;
    return ((Fn)g_other_orig)(ecx, edx) + 100;
}

int main() {
    printf("test_callsite\n");
    using namespace callsite;

    // The client's two calls (build 5875).
    const uint8_t upd[5] = {0xE8, 0x2D, 0x00, 0x00, 0x00}; // 0x482E6E call 0x482EA0
    const uint8_t pl[5] = {0xE8, 0xE0, 0xDC, 0x02, 0x00};  // 0x48377B call 0x4B1460
    check("0x482E6E decodes to call 0x482EA0", callTarget(upd, 0x482E6E) == 0x482EA0);
    check("0x48377B decodes to call 0x4B1460", callTarget(pl, 0x48377B) == 0x4B1460);

    const uintptr_t SITE = 0x48377B, FN = 0x4B1460, DET = 0x10001230, OTH = 0x20004560;
    uint8_t buf[8];
    memset(buf, 0xCC, sizeof buf);
    memcpy(buf, pl, 5);
    uintptr_t orig = 0;
    check("client's call recognised", check(buf, SITE, FN, DET) == ORIGINAL);
    check("on: ok", set(buf, SITE, true, FN, DET, &orig, write) == OK);
    check("on: call points to the detour", callTarget(buf, SITE) == DET && buf[0] == 0xE8 && buf[5] == 0xCC);
    check("on: original = client's function, one write", orig == FN && g_writes == 1);
    check("on again: no write", set(buf, SITE, true, FN, DET, &orig, write) == OK && g_writes == 1);
    check("off: ok", set(buf, SITE, false, FN, DET, &orig, write) == OK);
    check("off: client's bytes restored", memcmp(buf, pl, 5) == 0 && g_writes == 2);
    check("off again: no write", set(buf, SITE, false, FN, DET, &orig, write) == OK && g_writes == 2);

    // Another DLL redirected the call before us: chain through it.
    uint8_t ob[5];
    int32_t rel = (int32_t)(OTH - (SITE + 5));
    ob[0] = 0xE8;
    memcpy(ob + 1, &rel, 4);
    check("other DLL's redirect seen as OTHER", check(ob, SITE, FN, DET) == OTHER);
    check("on over a redirect: chained", set(ob, SITE, true, FN, DET, &orig, write) == CHAINED);
    check("chained: original = the other DLL's target", orig == OTH && callTarget(ob, SITE) == DET);
    check("off: the other DLL's redirect restored", set(ob, SITE, false, FN, DET, &orig, write) == OK &&
                                                         callTarget(ob, SITE) == OTH);

    // Somebody redirected on top of ours: leave it.
    memcpy(buf, pl, 5);
    set(buf, SITE, true, FN, DET, &orig, write);
    memcpy(buf + 1, &rel, 4);
    int w = g_writes;
    check("off with a redirect on top of ours: left", set(buf, SITE, false, FN, DET, &orig, write) == LEFT);
    check("left: nothing written", g_writes == w && callTarget(buf, SITE) == OTH);

    // Not a call (NOPed, a jmp, a far call): nothing written.
    uint8_t nb[5] = {0x90, 0x90, 0x90, 0x90, 0x90};
    check("NOPs: not a call, nothing written",
          set(nb, SITE, true, FN, DET, &orig, write) == NOT_A_CALL && nb[1] == 0x90 && g_writes == w);
    uint8_t jb[5] = {0xE9, 0xE0, 0xDC, 0x02, 0x00};
    check("jmp rel32: not a call", set(jb, SITE, true, FN, DET, &orig, write) == NOT_A_CALL && jb[0] == 0xE9);

    // Real execution: caller `call fn; ret` at +0, fn `mov eax,42; ret` at +32.
    uint8_t *mem = (uint8_t *)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memset(mem, 0xCC, 64);
    uintptr_t site = (uintptr_t)mem, fn = (uintptr_t)(mem + 32);
    rel = (int32_t)(fn - (site + 5));
    mem[0] = 0xE8;
    memcpy(mem + 1, &rel, 4);
    mem[5] = 0xC3;
    const uint8_t body[6] = {0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3};
    memcpy(mem + 32, body, 6);
    Fn caller = (Fn)mem;
    check("run unhooked: 42", caller(0, 0) == 42);
    check("run hooked: on", set(mem, site, true, fn, (uintptr_t)&detour, &g_orig, write) == OK);
    check("run hooked: detour then function (1042), once", caller(0, 0) == 1042 && g_detour_calls == 1);
    set(mem, site, false, fn, (uintptr_t)&detour, &g_orig, write);
    check("run after off: 42, detour not called", caller(0, 0) == 42 && g_detour_calls == 1);

    // Another DLL's redirect first, then ours: both run.
    g_other_orig = fn;
    rel = (int32_t)((uintptr_t)&otherDll - (site + 5));
    memcpy(mem + 1, &rel, 4);
    check("run with another DLL's redirect: 142", caller(0, 0) == 142 && g_other_calls == 1);
    check("run chained: on", set(mem, site, true, fn, (uintptr_t)&detour, &g_orig, write) == CHAINED);
    check("run chained: ours, theirs, function (1142)",
          caller(0, 0) == 1142 && g_detour_calls == 2 && g_other_calls == 2);
    set(mem, site, false, fn, (uintptr_t)&detour, &g_orig, write);
    check("run after off: their redirect still works (142)", caller(0, 0) == 142 && g_detour_calls == 2);
    VirtualFree(mem, 0, MEM_RELEASE);

    printf(g_failures ? "test_callsite: %d FAILED\n" : "test_callsite: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
