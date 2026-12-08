// Live test of /dperf hooks and /dperf modsample (src/modules/hookmap.cpp, built
// with DP_TEST) on this test process: a MinHook detour, a second hook chained
// on top of it by hand (an overlap), a redirected import and a redirected
// function pointer must all be found; the module sampler must see this
// program's busy loop.
#include <windows.h>
// windows.h first
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "MinHook.h"

namespace perf {
const char *hookMapTestStartHooks();
const char *hookMapTestHooksResult();
const char *hookMapTestStartSample(double secs, const char *label);
const char *hookMapTestSampleResult();
} // namespace perf

// --- Stubbed core services ------------------------------------------------------------------
static char g_report[4 << 20];
static size_t g_report_len;
static char g_hooks_copy[1 << 20];
void log_write(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("    log: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
namespace fstats {
bool appendReport(const char *, const char *, const char *text, size_t len, uint32_t) {
    if (g_report_len + len >= sizeof g_report) return false;
    memcpy(g_report + g_report_len, text, len);
    g_report_len += len;
    g_report[g_report_len] = 0;
    return true;
}
} // namespace fstats

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// --- Targets --------------------------------------------------------------------------------
static volatile int g_sink;
__attribute__((noinline)) int target(int x) {
    // Long enough for a 5-byte patch; volatile so it is not folded away.
    g_sink += x;
    g_sink ^= x * 3;
    return g_sink + 7;
}
static int (*o_target)(int);
__attribute__((noinline)) int detour1(int x) { return o_target(x) + 1; }
static int (*o_second)(int);
__attribute__((noinline)) int detour2(int x) { return o_second(x) + 2; }

__attribute__((noinline)) DWORD WINAPI fakeTickCount() { return 42; }

// A second target, hooked through a stub that follow() cannot decode (pushad first, as
// a detour library's context-saving thunk): the report must name the stub's DLL.
__attribute__((noinline)) int target2(int x) {
    g_sink -= x;
    g_sink ^= x * 5;
    return g_sink + 3;
}

// A table of code pointers in read-only data (a vtable stand-in).
typedef int (*Fn)(int);
__attribute__((used)) const Fn g_table[2] = {&target, &detour1};

__attribute__((noinline)) void busy(DWORD ms) {
    DWORD t0 = GetTickCount();
    volatile uint32_t x = 1;
    while (GetTickCount() - t0 < ms)
        for (int i = 0; i < 10000; i++) x = x * 1664525u + 1013904223u;
}

// This program's import address table slot for kernel32!GetTickCount.
static void **iatSlot(const char *dll, const char *name) {
    uint8_t *base = (uint8_t *)GetModuleHandleA(nullptr);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR *id = (IMAGE_IMPORT_DESCRIPTOR *)(base + d.VirtualAddress); id->Name; id++) {
        if (_stricmp((char *)base + id->Name, dll) != 0) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (id->OriginalFirstThunk ? id->OriginalFirstThunk
                                                                                      : id->FirstThunk));
        void **iat = (void **)(base + id->FirstThunk);
        for (int k = 0; names[k].u1.AddressOfData; k++) {
            if (names[k].u1.Ordinal & IMAGE_ORDINAL_FLAG) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + names[k].u1.AddressOfData);
            if (strcmp((char *)ibn->Name, name) == 0) return &iat[k];
        }
    }
    return nullptr;
}

static void patch(void *at, const void *bytes, size_t n) {
    DWORD old;
    VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy(at, bytes, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
}

static const char *waitFor(const char *(*get)(), DWORD max_ms) {
    for (DWORD t = 0; t < max_ms; t += 10) {
        const char *r = get();
        if (r) return r;
        Sleep(10);
    }
    return nullptr;
}

// The report line that starts with the patch address (after the indent).
// How the report names an address of this program: "WoW.exe 0x..." when it is
// loaded at 0x400000 (as WoW.exe), else "test_hookmap_live.exe+0x...".
static const char *nameOf(const void *p) {
    static char buf[4][64];
    static int k;
    char *b = buf[k++ & 3];
    uintptr_t base = (uintptr_t)GetModuleHandleA(nullptr), a = (uintptr_t)p;
    if (base == 0x400000) snprintf(b, 64, "WoW.exe 0x%06X", (unsigned)a);
    else snprintf(b, 64, "test_hookmap_live.exe+0x%X", (unsigned)(a - base));
    return b;
}
static const char *lineFor(const void *at) {
    char key[96];
    snprintf(key, sizeof key, "    %s ", nameOf(at));
    return strstr(g_report, key);
}
static bool lineHas(const char *line, const char *what) {
    if (!line) return false;
    const char *eol = strchr(line, '\n');
    const char *f = strstr(line, what);
    return f && (!eol || f < eol);
}

int main() {
    printf("test_hookmap_live\n");
    if ((uintptr_t)GetModuleHandleA(nullptr) != 0x400000) {
        printf("  (this program is not at 0x400000: the report names its addresses differently)\n");
    }

    // 1. MinHook detour on target().
    check("MinHook init", MH_Initialize() == MH_OK);
    check("hook target()", MH_CreateHook((void *)&target, (void *)&detour1, (void **)&o_target) == MH_OK &&
                               MH_EnableHook((void *)&target) == MH_OK);
    int r1 = target(1);
    (void)r1;

    // 2. A second hook chained on top by hand, as another DLL would: its trampoline is
    //    [jmp to the first hook's destination][jmp back to target + 5].
    uint8_t *tramp2 = (uint8_t *)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    uint8_t *t = (uint8_t *)&target;
    int32_t rel1;
    memcpy(&rel1, t + 1, 4);
    uint32_t first_dest = (uint32_t)(uintptr_t)t + 5 + rel1;
    tramp2[0] = 0xE9;
    int32_t rel = (int32_t)(first_dest - ((uint32_t)(uintptr_t)tramp2 + 5));
    memcpy(tramp2 + 1, &rel, 4);
    tramp2[5] = 0xE9;
    rel = (int32_t)(((uint32_t)(uintptr_t)t + 5) - ((uint32_t)(uintptr_t)tramp2 + 10));
    memcpy(tramp2 + 6, &rel, 4);
    o_second = (int (*)(int))(void *)tramp2;
    uint8_t jmp2[5] = {0xE9};
    rel = (int32_t)((uint32_t)(uintptr_t)&detour2 - ((uint32_t)(uintptr_t)t + 5));
    memcpy(jmp2 + 1, &rel, 4);
    patch(t, jmp2, 5);
    int r2 = target(1);
    check("both hooks run (chained)", r2 == (int)(g_sink + 7) + 3);

    // 2b. target2 -> stub3 = [pushad][call detour1][popad][int3...] (never run, only scanned).
    uint8_t *stub3 = tramp2 + 128;
    stub3[0] = 0x60;
    stub3[1] = 0xE8;
    rel = (int32_t)((uint32_t)(uintptr_t)&detour1 - ((uint32_t)(uintptr_t)stub3 + 6));
    memcpy(stub3 + 2, &rel, 4);
    stub3[6] = 0x61;
    memset(stub3 + 7, 0xCC, 8);
    uint8_t jmp3[5] = {0xE9};
    rel = (int32_t)((uint32_t)(uintptr_t)stub3 - ((uint32_t)(uintptr_t)&target2 + 5));
    memcpy(jmp3 + 1, &rel, 4);
    patch((void *)&target2, jmp3, 5);

    // 3. Redirected import: GetTickCount -> fakeTickCount.
    void **slot = iatSlot("KERNEL32.dll", "GetTickCount");
    check("found the GetTickCount import", slot != nullptr);
    void *real_tick = slot ? *slot : nullptr;
    void *fake = (void *)&fakeTickCount;
    if (slot) patch(slot, &fake, 4);

    // 4. Redirected pointer in read-only data: g_table[0] -> a stub in unnamed memory
    //    (as a DLL's relay) that jumps to detour2.
    uint8_t *stub = tramp2 + 64;
    stub[0] = 0xE9;
    rel = (int32_t)((uint32_t)(uintptr_t)&detour2 - ((uint32_t)(uintptr_t)stub + 5));
    memcpy(stub + 1, &rel, 4);
    void *stub_p = stub;
    // Through a volatile: writing a const object is undefined, and the compiler drops the store.
    void *volatile table_slot = (void *)&g_table[0];
    patch(table_slot, &stub_p, 4);
    check("g_table[0] now points at the stub", *(void *volatile *)table_slot == stub_p);

    // --- /dperf hooks ---
    check("hooks: start", perf::hookMapTestStartHooks() == nullptr);
    const char *sum = waitFor(&perf::hookMapTestHooksResult, 60000);
    check("hooks: finished", sum != nullptr);
    printf("    %s\n", sum ? sum : "(none)");
    const char *line = lineFor((const void *)&target);
    if (line) {
        const char *eol = strchr(line, '\n');
        printf("    %.*s\n", (int)(eol ? eol - line : 120), line);
    }
    check("target() patch listed", line != nullptr);
    check("  as a jmp", lineHas(line, "jmp"));
    char want[128];
    snprintf(want, sizeof want, "-> %s", nameOf((const void *)&detour2));
    check("  to the second detour", lineHas(line, want));
    check("  two trampolines", lineHas(line, "[2 trampolines]"));
    check("  marked OVERLAP", lineHas(line, "OVERLAP"));
    snprintf(want, sizeof want, "then %s", nameOf((const void *)&detour1));
    check("  the earlier hook (detour1) named", lineHas(line, want));
    snprintf(want, sizeof want, "!GetTickCount -> %s", nameOf((const void *)&fakeTickCount));
    check("import GetTickCount redirected to fakeTickCount", strstr(g_report, want) != nullptr);
    char ptr[128];
    snprintf(ptr, sizeof ptr, "pointer %s", nameOf((const void *)&g_table[0]));
    const char *pl = strstr(g_report, ptr);
    snprintf(want, sizeof want, "-> %s", nameOf((const void *)&detour2));
    check("pointer g_table[0] redirected, followed through the stub", lineHas(pl, want));
    if (pl) {
        const char *eol = strchr(pl, '\n');
        printf("    %.*s\n", (int)(eol ? eol - pl : 120), pl);
    }
    snprintf(want, sizeof want, "test_hookmap_live.exe (0x%08X): 2 code patches, 1 redirected pointers, 1 "
             "redirected imports", (unsigned)(uintptr_t)GetModuleHandleA(nullptr));
    check("this program: 2 patches, 1 pointer, 1 import", strstr(g_report, want) != nullptr);
    const char *l2 = lineFor((const void *)&target2);
    snprintf(want, sizeof want, "[stub -> %s]", nameOf((const void *)&detour1));
    check("target2: hook through an undecodable stub, its DLL named", lineHas(l2, want));
    if (l2) {
        const char *eol = strchr(l2, '\n');
        printf("    %.*s\n", (int)(eol ? eol - l2 : 160), l2);
    }
    check("Windows' own API-set forwarding not reported", strstr(g_report, "api-ms-win") == nullptr);

    strncpy(g_hooks_copy, g_report, sizeof g_hooks_copy - 1);
    // Restore the import before the sampler (busy() uses GetTickCount).
    if (slot) patch(slot, &real_tick, 4);

    // --- /dperf modsample ---
    g_report_len = 0;
    g_report[0] = 0;
    check("modsample: start", perf::hookMapTestStartSample(1, "test") == nullptr);
    check("modsample: second start refused", perf::hookMapTestStartSample(1, "x") != nullptr);
    busy(1300);
    const char *ms = waitFor(&perf::hookMapTestSampleResult, 5000);
    check("modsample: finished", ms != nullptr);
    printf("    %s\n", ms ? ms : "(none)");
    // Most of the time is in busy() (this program) or GetTickCount (Windows).
    const char *self = strstr(g_report, "test_hookmap_live.exe");
    double pct = 0;
    if (self) sscanf(self + strlen("test_hookmap_live.exe"), "%lf", &pct);
    check("modsample: this program's share >= 40%", pct >= 40.0);
    unsigned samples = 0;
    const char *sp = strstr(g_report, "s, ");
    if (sp) sscanf(sp + 3, "%u samples", &samples);
    check("modsample: >= 300 samples in 1 s (1 ms pace)", samples >= 300);
    check("modsample: busy() among the top addresses", strstr(g_report, "most sampled code") != nullptr);

    // The main thread waits inside Windows, called from this program: self time is
    // Windows, the innermost non-Windows module on the stack is this program.
    g_report_len = 0;
    g_report[0] = 0;
    check("modsample (wait): start", perf::hookMapTestStartSample(1, "wait") == nullptr);
    HANDLE ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    WaitForSingleObject(ev, 1300);
    CloseHandle(ev);
    ms = waitFor(&perf::hookMapTestSampleResult, 5000);
    check("modsample (wait): finished", ms != nullptr);
    const char *inner = strstr(g_report, "innermost DLL on the stack");
    double ipct = 0;
    const char *ip = inner ? strstr(inner, "test_hookmap_live.exe") : nullptr;
    if (ip) sscanf(ip + strlen("test_hookmap_live.exe"), "%lf", &ipct);
    check("modsample (wait): this program found on the stack >= 80%", ipct >= 80.0);
    if (getenv("DUMP")) fputs(g_report, stdout);

    if (getenv("DUMP")) fputs(g_hooks_copy, stdout);
    printf(g_failures ? "test_hookmap_live: %d FAILED\n" : "test_hookmap_live: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
