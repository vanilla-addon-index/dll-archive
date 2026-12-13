// Test of allocstats (1.0.1, src/modules/allocstats.cpp built with DP_TEST): the record
// table, the caller walk and the report text, then the real hooks on this process's
// ntdll (NtAllocateVirtualMemory, NtFreeVirtualMemory, RtlAllocateHeap,
// RtlReAllocateHeap) and on a stand-in for the client's SMemAlloc, driven through
// VirtualAlloc, HeapAlloc, malloc and a growable heap. Ends with the cost per heap call
// with the hooks off, on (not armed) and armed.
#include <windows.h>
// windows.h first
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "MinHook.h"

#include "../src/core/timing.h"
#include "../src/modules/allocstats.h"

// --- Stubbed core services ------------------------------------------------------------------
void log_write(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("    log: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
bool hook_set_enabled(uintptr_t target, void *detour, void **original, bool on, const char *name) {
    if (on && !*original) {
        MH_STATUS c = MH_CreateHook((LPVOID)target, detour, original);
        if (c != MH_OK) {
            printf("    MH_CreateHook %s: %s\n", name, MH_StatusToString(c));
            return false;
        }
    }
    if (!*original) return !on;
    MH_STATUS s = on ? MH_EnableHook((LPVOID)target) : MH_DisableHook((LPVOID)target);
    return s == MH_OK || s == MH_ERROR_ENABLED || s == MH_ERROR_DISABLED;
}
void hooks_batch_begin() {}
bool hooks_batch_end() { return true; }
namespace fstats {
volatile DWORD g_main_tid;
}

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-70s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

using namespace allocstats;

// --- Callers with known address ranges ---------------------------------------------------------
static volatile uint32_t g_sink;
#define CALLER __attribute__((noinline, used))

// Stand-in for the client's SMemAlloc as VanillaHelpers' allocator: commits its own pages.
extern "C" CALLER void *__stdcall fakeSMemAlloc(uint32_t size, const char *, uint32_t, uint32_t) {
    g_sink += size;
    void *p = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_sink ^= (uint32_t)(uintptr_t)p;
    return p;
}
extern "C" CALLER void *__stdcall fakeSMemReAlloc(void *p, uint32_t size, const char *, uint32_t, uint32_t) {
    g_sink += size;
    g_sink ^= (uint32_t)(uintptr_t)p;
    return p;
}
static void *(__stdcall *volatile g_smem)(uint32_t, const char *, uint32_t, uint32_t) = &fakeSMemAlloc;

extern "C" CALLER void *callVirtualAlloc(size_t n) {
    void *p = VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_sink++;
    return p;
}
extern "C" CALLER void callVirtualFree(void *p) {
    VirtualFree(p, 0, MEM_RELEASE);
    g_sink++;
}
extern "C" CALLER void *callHeapAlloc(size_t n) {
    void *p = HeapAlloc(GetProcessHeap(), 0, n);
    g_sink++;
    return p;
}
extern "C" CALLER void *callMalloc(size_t n) {
    void *p = malloc(n);
    g_sink++;
    return p;
}
extern "C" CALLER void *callBigHeap(HANDLE h, size_t n) {
    void *p = HeapAlloc(h, 0, n); // above the heap's largest block: its own pages (NtAllocateVirtualMemory)
    g_sink++;
    return p;
}
extern "C" CALLER void *callSmem(uint32_t n) {
    void *p = g_smem(n, "test.cpp", 1, 0);
    g_sink++;
    return p;
}
extern "C" CALLER void callerEnd() { g_sink++; }

struct Fn {
    const char *name;
    uintptr_t at;
};
static Fn g_fns[] = {
    {"fakeSMemAlloc", (uintptr_t)&fakeSMemAlloc}, {"fakeSMemReAlloc", (uintptr_t)&fakeSMemReAlloc},
    {"callVirtualAlloc", (uintptr_t)&callVirtualAlloc}, {"callVirtualFree", (uintptr_t)&callVirtualFree},
    {"callHeapAlloc", (uintptr_t)&callHeapAlloc}, {"callMalloc", (uintptr_t)&callMalloc},
    {"callBigHeap", (uintptr_t)&callBigHeap}, {"callSmem", (uintptr_t)&callSmem},
};

// Address as "<function>+0x.." when it is inside one of the callers above (nearest below,
// within 0x200), else as hex.
static void fmtAddr(char *out, size_t n, uint32_t a) {
    const Fn *best = nullptr;
    for (const Fn &f : g_fns)
        if (f.at <= a && a - f.at < 0x200 && (!best || f.at > best->at)) best = &f;
    if (best) snprintf(out, n, "%s+0x%X", best->name, (unsigned)(a - best->at));
    else snprintf(out, n, "0x%08X", a);
}
static uint32_t g_exe_lo, g_exe_hi;
static void modName(char *out, size_t n, uint32_t a) {
    snprintf(out, n, "%s", a >= g_exe_lo && a < g_exe_hi ? "test_allocstats.exe" : "?");
}

static char g_text[64 * 1024];
static size_t freeze(int64_t start) {
    allocstats::frameEnd(true, start, timing::now());
    size_t n = allocstats::formatFreeze(g_text, sizeof g_text, start, 200.0, &modName, &fmtAddr);
    printf("%s", g_text);
    return n;
}

static DWORD WINAPI otherThread(void *) {
    void *p = callVirtualAlloc(1 << 16);
    callVirtualFree(p);
    void *h = callHeapAlloc(100);
    HeapFree(GetProcessHeap(), 0, h);
    return 0;
}

// ns per HeapAlloc + HeapFree pair.
static double heapCost(int n) {
    HANDLE heap = GetProcessHeap();
    int64_t t0 = timing::now();
    for (int i = 0; i < n; i++) {
        void *p = HeapAlloc(heap, 0, 64 + (i & 63));
        HeapFree(heap, 0, p);
    }
    return timing::ms(timing::now() - t0) * 1e6 / n;
}

int main() {
    {
        HMODULE exe = GetModuleHandleA(nullptr);
        const IMAGE_NT_HEADERS *nt =
            (const IMAGE_NT_HEADERS *)((const uint8_t *)exe + ((const IMAGE_DOS_HEADER *)exe)->e_lfanew);
        g_exe_lo = (uint32_t)(uintptr_t)exe;
        g_exe_hi = g_exe_lo + nt->OptionalHeader.SizeOfImage;
    }

    printf("Record table:\n");
    {
        static Table<16> t;
        memset(&t, 0, sizeof t);
        t.add(P_VCOMMIT, 0, 0x1000, 0, 1, 4096, 10);
        t.add(P_VCOMMIT, 0, 0x1000, 0, 1, 8192, 5);
        t.add(P_VCOMMIT, F_UNDER_SMEM, 0x1000, 0x2000, 1, 100, 1);
        t.add(P_HEAP, 0, 0x1000, 0, 1, 50, 2);
        check("same key merged, other flags / path apart", t.nused == 3);
        check("totals per path", t.tot[P_VCOMMIT].calls == 3 && t.tot[P_VCOMMIT].bytes == 12388 &&
                                     t.tot[P_VCOMMIT].ticks == 16 && t.tot[P_HEAP].calls == 1);
        for (uint32_t i = 0; i < 40; i++) t.add(P_SMEM, 0, 0x5000 + i * 16, 0, 1, 1, 1);
        check("full table: records dropped, still in the totals",
              t.nused == 16 && t.dropped == 27 && t.tot[P_SMEM].calls == 40);
        static Table<64> s;
        memset(&s, 0, sizeof s);
        s.merge(t);
        s.merge(t);
        check("merge: totals doubled, dropped ones included",
              s.tot[P_SMEM].calls == 80 && s.tot[P_VCOMMIT].bytes == 2 * 12388 && s.nused == 16);
        t.clear();
        check("clear: empty, slots free", t.empty() && t.nused == 0 && t.dropped == 0 && !t.e[0].used);
        t.add(P_VFREE, 0, 0x9000, 0, 1, 1, 1);
        check("reused after clear", t.nused == 1 && t.tot[P_VFREE].calls == 1);
    }

    printf("Caller walk:\n");
    {
        // Fake stack: [fp] = next frame pointer, [fp+4] = return address. System range 0x7000-0x8000.
        static uint32_t stk[64];
        uint32_t base = (uint32_t)(uintptr_t)stk, hi = base + sizeof stk;
        auto at = [&](int i) { return base + 4 * i; };
        auto rd = [](uint32_t a) { return *(const uint32_t *)(uintptr_t)a; };
        auto sys = [](uint32_t a) { return a >= 0x7000 && a < 0x8000; };
        stk[4] = at(10);
        stk[5] = 0x7100; // sys
        stk[10] = at(20);
        stk[11] = 0x401234; // the caller
        check("direct caller outside the system modules", callerOf(0x401000, at(4), base, hi, rd, sys) == 0x401000);
        check("through two system frames", callerOf(0x7050, at(4), base, hi, rd, sys) == 0x401234);
        stk[10] = at(2); // goes down the stack
        stk[11] = 0x7200;
        check("broken chain (frame below the previous): 0", callerOf(0x7050, at(4), base, hi, rd, sys) == 0);
        check("frame pointer outside the stack: 0", callerOf(0x7050, 0x10, base, hi, rd, sys) == 0);
    }

    printf("Report text:\n");
    {
        static Table<64> t;
        memset(&t, 0, sizeof t);
        uint32_t va = (uint32_t)(uintptr_t)&callVirtualAlloc + 8, sm = (uint32_t)(uintptr_t)&callSmem + 8;
        t.add(P_VCOMMIT, F_UNDER_SMEM, (uint32_t)(uintptr_t)&fakeSMemAlloc + 8, sm, 2, 2 << 20, 2000);
        t.add(P_VCOMMIT, 0, va, 0, 1, 1 << 20, 500);
        t.add(P_SMEM, 0, sm, 0, 2, 2 << 20, 2100);
        t.add(P_HEAP, 0, 0x10, 0, 1, 64, 10); // outside the program: module "?"
        char buf[8192];
        Text o{buf, 0, sizeof buf};
        formatSection(o, "title", t, 1000000, &modName, &fmtAddr, 10, 10);
        printf("%s", buf);
        check("total line, KB and ms",
              strstr(buf, "alloc total: vcommit 3/3072 KB/2.5 ms, heap 1/0 KB/0.0 ms, smem 2/2048 KB/2.1 ms\n"));
        check("module lines, biggest first",
              strstr(buf, "alloc module test_allocstats.exe: vcommit 3/3072 KB/2.5 ms, smem 2/2048 KB/2.1 ms\n"
                          "alloc module ?: heap 1/0 KB/0.0 ms\n"));
        check("site line with flags and via, slowest first",
              strstr(buf, "alloc site smem callSmem+0x8: 2/2048 KB/2.1 ms\n"
                          "alloc site vcommit+smem fakeSMemAlloc+0x8 via callSmem+0x8: 2/2048 KB/2.0 ms\n"));
    }

    printf("Live hooks on this process:\n");
    MH_Initialize();
    fstats::g_main_tid = GetCurrentThreadId();
    allocstats::testSetStormTargets((uintptr_t)&fakeSMemAlloc, (uintptr_t)&fakeSMemReAlloc);
    heapCost(200000); // warm-up
    double cost_off = heapCost(200000);
    check("allocstats on", allocstats::setOn(true) && allocstats::isOn());
    {
        printf(" frame 1 (not armed):\n");
        int64_t start = timing::now();
        void *p = callVirtualAlloc(256 << 10);
        callVirtualFree(p);
        void *h = callHeapAlloc(100);
        HeapFree(GetProcessHeap(), 0, h);
        HANDLE th = CreateThread(nullptr, 0, &otherThread, nullptr, 0, nullptr);
        WaitForSingleObject(th, 5000);
        CloseHandle(th);
        freeze(start);
        check("commit charged to its caller", strstr(g_text, "alloc site vcommit callVirtualAlloc+0x") != nullptr);
        check("release charged to its caller", strstr(g_text, "alloc site vfree callVirtualFree+0x") != nullptr);
        check("commit size 256 KB", strstr(g_text, "callVirtualAlloc+0x") &&
                                        strstr(strstr(g_text, "alloc site vcommit callVirtualAlloc+0x"), ": 1/256 KB/"));
        check("heap not timed while not armed", !strstr(g_text, "alloc site heap") && !strstr(g_text, "callHeapAlloc"));
        check("not armed noted in the title", strstr(g_text, "heap and SMemAlloc not measured") != nullptr);
        check("other threads not counted", strstr(g_text, "alloc total: vcommit 1/256 KB/") != nullptr);
    }
    {
        printf(" frame 2 (armed):\n");
        int64_t start = timing::now();
        allocstats::arm(start);
        void *h = callHeapAlloc(1000);
        void *m = callMalloc(2000);
        HANDLE heap = HeapCreate(0, 0, 0);
        void *big = callBigHeap(heap, 4 << 20);
        void *s = callSmem(128 << 10);
        size_t n = freeze(start);
        HeapFree(GetProcessHeap(), 0, h);
        free(m);
        HeapFree(heap, 0, big);
        HeapDestroy(heap);
        VirtualFree(s, 0, MEM_RELEASE);
        check("report written", n > 0);
        check("armed time in the title", strstr(g_text, "heap and SMemAlloc from ") != nullptr);
        check("HeapAlloc charged to its caller", strstr(g_text, "alloc site heap callHeapAlloc+0x") != nullptr);
        check("malloc charged to its caller (C runtime skipped)",
              strstr(g_text, "alloc site heap callMalloc+0x") != nullptr);
        check("big heap block: heap record", strstr(g_text, "alloc site heap callBigHeap+0x") != nullptr);
        check("big heap block: its pages marked +heap, same caller",
              strstr(g_text, "alloc site vcommit+heap callBigHeap+0x") != nullptr);
        check("SMemAlloc: charged to its caller", strstr(g_text, "alloc site smem callSmem+0x") != nullptr);
        check("commit inside SMemAlloc: +smem, via its caller",
              strstr(g_text, "alloc site vcommit+smem fakeSMemAlloc+0x") &&
                  strstr(strstr(g_text, "alloc site vcommit+smem fakeSMemAlloc+0x"), " via callSmem+0x"));
        check("session so far: 2 freezes", strstr(g_text, "alloc session so far: 2 freezes") != nullptr);
    }
    {
        printf(" frame 3 (short frame):\n");
        int64_t start = timing::now();
        void *p = callVirtualAlloc(64 << 10);
        allocstats::frameEnd(false, start, timing::now());
        callVirtualFree(p);
        allocstats::frameEnd(false, timing::now(), timing::now());
        allocstats::formatFreeze(g_text, sizeof g_text, start, 10.0, &modName, &fmtAddr);
        check("short frame: records dropped, nothing to report", strstr(g_text, "not recorded for this frame") != nullptr);
    }
    {
        char s[16384];
        allocstats::testSessionText(s, sizeof s, &modName, &fmtAddr);
        printf("%s", s);
        check("session: 2 freezes", strstr(s, "allocstats session: 2 freezes") != nullptr);
        check("session: module and sites", strstr(s, "alloc module test_allocstats.exe: vcommit ") &&
                                               strstr(s, "alloc site vcommit callVirtualAlloc+0x"));
    }
    double cost_on = heapCost(200000);
    allocstats::arm(timing::now());
    double cost_armed = heapCost(200000);
    allocstats::frameEnd(false, timing::now(), timing::now());
    check("allocstats off", allocstats::setOn(false) && !allocstats::isOn());
    {
        int64_t start = timing::now();
        void *p = callVirtualAlloc(64 << 10);
        callVirtualFree(p);
        allocstats::frameEnd(true, start, timing::now());
        check("off: hooks gone, nothing recorded",
              allocstats::formatFreeze(g_text, sizeof g_text, start, 10.0, &modName, &fmtAddr) == 0);
    }
    printf("Cost of a HeapAlloc + HeapFree pair on the main thread: off %.1f ns, on %.1f ns, armed %.1f ns\n",
           cost_off, cost_on, cost_armed);
    check("on but not armed: at most 30% + 10 ns more per pair", cost_on < cost_off * 1.3 + 10.0);
    MH_Uninitialize();

    printf(g_failures ? "\n%d FAILED\n" : "\nall passed\n", g_failures);
    return g_failures ? 1 : 0;
}
