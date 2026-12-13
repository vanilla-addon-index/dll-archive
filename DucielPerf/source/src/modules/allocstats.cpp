// Memory allocation in freezes (allocstats, 1.0.1): who allocates, how much and for how
// long during the frames the freeze watchdog reports. Measurement only.
//
// Hooks (only while the setting is on), main thread only (other threads go straight
// through after one thread id compare):
//   ntdll NtAllocateVirtualMemory / NtFreeVirtualMemory: every page commit, reservation
//     and release (VirtualAlloc, heap growth, Storm or VanillaHelpers regions...), timed
//     in every frame: they are rare (a system call each), so this costs nothing measurable.
//   ntdll RtlAllocateHeap / RtlReAllocateHeap (HeapAlloc, malloc, operator new of every
//     DLL) and the client's SMemAlloc 0x6462E0 / SMemReAlloc 0x646320: called thousands
//     of times per frame, so outside a long frame they only count their nesting depth
//     (so a page commit made inside them is marked +heap / +smem) and the caller of
//     SMemAlloc. The watchdog arms them once the frame has lasted a third of its
//     threshold; from then until the frame ends they are timed and charged too.
// Caller: the first return address outside Windows and the C runtimes (allocstats_core.h).
// At each frame end the records are dropped, or kept for the watchdog report when the
// frame reached the threshold; the report adds them to the session totals.
//
// Report (ducielperf_freezes.log, after the Lua part of each freeze), "alloc" lines:
// totals per path, per module, top sites, the session so far. /dperf allocstats prints the
// session and writes it to the same file. tools/allocstats.py sums a whole log.
#include <windows.h>
// windows.h first
#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/timing.h"
#include "allocstats.h"
#include "framestats.h"
#ifndef DP_TEST
#include "../core/lua.h"
#endif

namespace allocstats {
namespace {

#ifdef DP_TEST
uintptr_t g_smem_alloc_addr, g_smem_realloc_addr;
#else
constexpr uintptr_t g_smem_alloc_addr = 0x6462E0;   // SMemAlloc   __stdcall(size, file, line, flags)
constexpr uintptr_t g_smem_realloc_addr = 0x646320; // SMemReAlloc __stdcall(ptr, size, file, line, flags)
#endif

typedef LONG(NTAPI *NtAllocFn)(HANDLE, PVOID *, ULONG_PTR, PSIZE_T, ULONG, ULONG);
typedef LONG(NTAPI *NtFreeFn)(HANDLE, PVOID *, PSIZE_T, ULONG);
typedef PVOID(NTAPI *HeapAllocFn)(PVOID, ULONG, SIZE_T);
typedef PVOID(NTAPI *HeapReAllocFn)(PVOID, ULONG, PVOID, SIZE_T);
typedef void *(__stdcall *SMemAllocFn)(uint32_t, const char *, uint32_t, uint32_t);
typedef void *(__stdcall *SMemReAllocFn)(void *, uint32_t, const char *, uint32_t, uint32_t);

NtAllocFn o_ntAlloc;
NtFreeFn o_ntFree;
HeapAllocFn o_heapAlloc;
HeapReAllocFn o_heapReAlloc;
SMemAllocFn o_smemAlloc;
SMemReAllocFn o_smemReAlloc;
uintptr_t g_ntAlloc, g_ntFree, g_heapAlloc, g_heapReAlloc;

volatile bool g_on;
volatile bool g_armed;
volatile int64_t g_armed_at;

// Main thread only (written by the hooks and frameEnd).
int g_smem_depth, g_heap_depth;
uint32_t g_smem_caller; // caller of the outermost SMemAlloc running
Table<1024> g_cur;      // this frame
uint32_t g_faults0;     // page faults at this frame's start
uint64_t g_commit0;     // commit charge at this frame's start

// The last slow frame (main thread writes, the watchdog reads).
struct Slow {
    Table<1024> t;
    int64_t start;
    double armed_ms; // heap and SMemAlloc measured from this time into the frame (-1: never)
    uint32_t faults;
    int64_t commit_delta;
} g_slow;

// Session totals (watchdog thread writes; readers on the main thread only print them).
Table<2048> g_session;
uint32_t g_sess_freezes;
double g_sess_ms, g_sess_alloc_ms;
uint64_t g_sess_faults;

// --- Windows and C runtime modules (append-only: entries are written before the count) ---
struct Range {
    uint32_t lo, hi;
};
Range g_sys[32];
volatile LONG g_nsys;

bool isSys(uint32_t a) {
    LONG n = g_nsys;
    for (LONG i = 0; i < n; i++)
        if (a >= g_sys[i].lo && a < g_sys[i].hi) return true;
    return false;
}

bool sysName(const char *name) {
    char low[64];
    size_t i = 0;
    for (; name[i] && i < sizeof low - 1; i++) low[i] = (name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i];
    low[i] = 0;
    static const char *const exact[] = {"ntdll.dll", "kernel32.dll", "kernelbase.dll", "ucrtbase.dll",
                                        "msvcrt.dll", nullptr};
    for (const char *const *e = exact; *e; e++)
        if (strcmp(low, *e) == 0) return true;
    static const char *const prefix[] = {"msvcr", "msvcp", "vcruntime", nullptr};
    for (const char *const *p = prefix; *p; p++)
        if (strncmp(low, *p, strlen(*p)) == 0) return true;
    return false;
}

// Adds the Windows and C runtime modules loaded since the last call. Not on a hook path.
void refreshSys() {
    HMODULE mods[512];
    DWORD need = 0;
    // EnumProcessModules lives in psapi; kernel32 exports it as K32EnumProcessModules.
    typedef BOOL(WINAPI * EnumFn)(HANDLE, HMODULE *, DWORD, LPDWORD);
    static EnumFn e = (EnumFn)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32EnumProcessModules");
    if (!e || !e(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    DWORD n = need / sizeof(HMODULE);
    if (n > 512) n = 512;
    for (DWORD i = 0; i < n; i++) {
        char path[MAX_PATH];
        if (!GetModuleFileNameA(mods[i], path, MAX_PATH)) continue;
        const char *base = strrchr(path, '\\');
        base = base ? base + 1 : path;
        if (!sysName(base)) continue;
        uint32_t lo = (uint32_t)(uintptr_t)mods[i];
        const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)((const uint8_t *)mods[i] +
                                                                ((const IMAGE_DOS_HEADER *)mods[i])->e_lfanew);
        uint32_t hi = lo + nt->OptionalHeader.SizeOfImage;
        bool known = false;
        for (LONG k = 0; k < g_nsys; k++) known |= g_sys[k].lo == lo;
        if (known || g_nsys >= 32) continue;
        g_sys[g_nsys].lo = lo;
        g_sys[g_nsys].hi = hi;
        MemoryBarrier();
        InterlockedIncrement(&g_nsys);
    }
}

// --- Process memory counters (page faults, commit charge) ---------------------------------
struct MemCounters {
    DWORD cb, PageFaultCount;
    SIZE_T PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
        QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage;
};
typedef BOOL(WINAPI *MemInfoFn)(HANDLE, MemCounters *, DWORD);
MemInfoFn g_meminfo;

void readMem(uint32_t *faults, uint64_t *commit) {
    MemCounters c;
    c.cb = sizeof c;
    if (g_meminfo && g_meminfo(GetCurrentProcess(), &c, sizeof c)) {
        *faults = c.PageFaultCount;
        *commit = c.PagefileUsage;
    } else {
        *faults = 0;
        *commit = 0;
    }
}

// --- Records -------------------------------------------------------------------------------
inline bool mainThread() { return fstats::g_main_tid && timing::threadId() == fstats::g_main_tid; }

// The code that asked, from a detour's return address and its caller's frame pointer
// (the EBP value at the detour's entry).
__attribute__((noinline)) uint32_t siteFrom(uint32_t ret, uint32_t caller_fp) {
    const uint32_t lo = (uint32_t)(uintptr_t)__builtin_frame_address(0);
    const uint32_t hi = (uint32_t)__readfsdword(4); // TEB StackBase
    return callerOf(
        ret, caller_fp, lo, hi, [](uint32_t a) { return *(const uint32_t *)(uintptr_t)a; }, &isSys);
}

// Inside a heap call, the heap detour itself is on the stack between ntdll's frames: a
// commit made to grow the heap (and a nested heap call) is charged to the outermost heap
// call's caller, walked from the state saved at that detour's entry.
uint32_t g_heap_ret, g_heap_fp;

inline uint8_t nestFlags() {
    return (uint8_t)((g_smem_depth ? F_UNDER_SMEM : 0) | (g_heap_depth ? F_UNDER_HEAP : 0));
}

inline void record(uint8_t path, uint8_t flags, uint32_t site, uint64_t bytes, int64_t ticks) {
    g_cur.add(path, flags, site, (flags & F_UNDER_SMEM) && g_smem_caller != site ? g_smem_caller : 0, 1, bytes,
              ticks);
}

// Return address and caller frame pointer of the detour this is used in (forces it a frame pointer).
#define DETOUR_RET() (uint32_t)(uintptr_t)__builtin_return_address(0)
#define DETOUR_CALLER_FP() (*(const uint32_t *)__builtin_frame_address(0))
#define DETOUR_SITE() (g_heap_depth ? siteFrom(g_heap_ret, g_heap_fp) : siteFrom(DETOUR_RET(), DETOUR_CALLER_FP()))

// --- Virtual memory: always timed (main thread) ------------------------------------------------
LONG NTAPI ntAllocDetour(HANDLE proc, PVOID *base, ULONG_PTR zero, PSIZE_T size, ULONG type, ULONG prot) {
    if (!g_on || !mainThread() || proc != (HANDLE)-1) return o_ntAlloc(proc, base, zero, size, type, prot);
    int64_t t0 = timing::now();
    LONG r = o_ntAlloc(proc, base, zero, size, type, prot);
    int64_t dt = timing::now() - t0;
    uint64_t bytes = r >= 0 && size ? *size : 0;
    record((type & MEM_COMMIT) ? P_VCOMMIT : P_VRESERVE, nestFlags(), DETOUR_SITE(), bytes, dt);
    return r;
}

LONG NTAPI ntFreeDetour(HANDLE proc, PVOID *base, PSIZE_T size, ULONG type) {
    if (!g_on || !mainThread() || proc != (HANDLE)-1) return o_ntFree(proc, base, size, type);
    int64_t t0 = timing::now();
    LONG r = o_ntFree(proc, base, size, type);
    int64_t dt = timing::now() - t0;
    uint64_t bytes = r >= 0 && size ? *size : 0;
    record(P_VFREE, nestFlags(), DETOUR_SITE(), bytes, dt);
    return r;
}

// --- Heap and SMemAlloc: depth always, timed once armed ----------------------------------------
#define HEAP_ENTER()                                                                                                   \
    if (!g_heap_depth) {                                                                                               \
        g_heap_ret = DETOUR_RET();                                                                                     \
        g_heap_fp = DETOUR_CALLER_FP();                                                                                \
    }

PVOID NTAPI heapAllocDetour(PVOID heap, ULONG flags, SIZE_T size) {
    if (!mainThread()) return o_heapAlloc(heap, flags, size);
    HEAP_ENTER();
    PVOID r;
    if (!g_armed) {
        g_heap_depth++;
        r = o_heapAlloc(heap, flags, size);
        g_heap_depth--;
        return r;
    }
    uint8_t nf = nestFlags();
    g_heap_depth++;
    int64_t t0 = timing::now();
    r = o_heapAlloc(heap, flags, size);
    int64_t dt = timing::now() - t0;
    record(P_HEAP, nf, siteFrom(g_heap_ret, g_heap_fp), size, dt);
    g_heap_depth--;
    return r;
}

PVOID NTAPI heapReAllocDetour(PVOID heap, ULONG flags, PVOID ptr, SIZE_T size) {
    if (!mainThread()) return o_heapReAlloc(heap, flags, ptr, size);
    HEAP_ENTER();
    PVOID r;
    if (!g_armed) {
        g_heap_depth++;
        r = o_heapReAlloc(heap, flags, ptr, size);
        g_heap_depth--;
        return r;
    }
    uint8_t nf = nestFlags();
    g_heap_depth++;
    int64_t t0 = timing::now();
    r = o_heapReAlloc(heap, flags, ptr, size);
    int64_t dt = timing::now() - t0;
    record(P_HEAP, nf, siteFrom(g_heap_ret, g_heap_fp), size, dt);
    g_heap_depth--;
    return r;
}

// The caller of SMemAlloc is its return address: WoW.exe or a DLL calls it directly.
void *__stdcall smemAllocDetour(uint32_t size, const char *file, uint32_t line, uint32_t flags) {
    if (!mainThread()) return o_smemAlloc(size, file, line, flags);
    const uint32_t ret = (uint32_t)(uintptr_t)__builtin_return_address(0);
    const uint8_t nf = nestFlags();
    const uint32_t saved = g_smem_caller;
    if (!g_smem_depth) g_smem_caller = ret;
    g_smem_depth++;
    void *r;
    if (!g_armed) r = o_smemAlloc(size, file, line, flags);
    else {
        int64_t t0 = timing::now();
        r = o_smemAlloc(size, file, line, flags);
        int64_t dt = timing::now() - t0;
        g_cur.add(P_SMEM, nf, ret, 0, 1, size, dt);
    }
    g_smem_depth--;
    g_smem_caller = saved;
    return r;
}

void *__stdcall smemReAllocDetour(void *ptr, uint32_t size, const char *file, uint32_t line, uint32_t flags) {
    if (!mainThread()) return o_smemReAlloc(ptr, size, file, line, flags);
    const uint32_t ret = (uint32_t)(uintptr_t)__builtin_return_address(0);
    const uint8_t nf = nestFlags();
    const uint32_t saved = g_smem_caller;
    if (!g_smem_depth) g_smem_caller = ret;
    g_smem_depth++;
    void *r;
    if (!g_armed) r = o_smemReAlloc(ptr, size, file, line, flags);
    else {
        int64_t t0 = timing::now();
        r = o_smemReAlloc(ptr, size, file, line, flags);
        int64_t dt = timing::now() - t0;
        g_cur.add(P_SMEM, nf, ret, 0, 1, size, dt);
    }
    g_smem_depth--;
    g_smem_caller = saved;
    return r;
}

bool applyHooks(bool on) {
    if (!g_ntAlloc) {
        HMODULE nt = GetModuleHandleA("ntdll.dll");
        g_ntAlloc = (uintptr_t)GetProcAddress(nt, "NtAllocateVirtualMemory");
        g_ntFree = (uintptr_t)GetProcAddress(nt, "NtFreeVirtualMemory");
        g_heapAlloc = (uintptr_t)GetProcAddress(nt, "RtlAllocateHeap");
        g_heapReAlloc = (uintptr_t)GetProcAddress(nt, "RtlReAllocateHeap");
    }
    if (!g_ntAlloc || !g_ntFree || !g_heapAlloc || !g_heapReAlloc) {
        LOG("allocstats: ntdll functions not found");
        return !on;
    }
    bool ok = true;
    hooks_batch_begin();
    ok &= hook_set_enabled(g_ntAlloc, (void *)&ntAllocDetour, (void **)&o_ntAlloc, on, "NtAllocateVirtualMemory");
    ok &= hook_set_enabled(g_ntFree, (void *)&ntFreeDetour, (void **)&o_ntFree, on, "NtFreeVirtualMemory");
    ok &= hook_set_enabled(g_heapAlloc, (void *)&heapAllocDetour, (void **)&o_heapAlloc, on, "RtlAllocateHeap");
    ok &= hook_set_enabled(g_heapReAlloc, (void *)&heapReAllocDetour, (void **)&o_heapReAlloc, on,
                           "RtlReAllocateHeap");
    if (g_smem_alloc_addr)
        ok &= hook_set_enabled(g_smem_alloc_addr, (void *)&smemAllocDetour, (void **)&o_smemAlloc, on, "SMemAlloc");
    if (g_smem_realloc_addr)
        ok &= hook_set_enabled(g_smem_realloc_addr, (void *)&smemReAllocDetour, (void **)&o_smemReAlloc, on,
                               "SMemReAlloc");
    ok &= hooks_batch_end();
    return ok;
}

size_t sessionText(char *out, size_t cap, ModuleNameFn name, FormatAddrFn fmt, int max_mods, int max_sites) {
    Text o{out, 0, cap};
    if (cap) out[0] = 0;
    char title[200];
    snprintf(title, sizeof title,
             "allocstats session: %u freezes, %.1f s, %.1f s of it measured for the heap and SMemAlloc, %llu page "
             "faults",
             g_sess_freezes, g_sess_ms / 1000.0, g_sess_alloc_ms / 1000.0, (unsigned long long)g_sess_faults);
    formatSection(o, title, g_session, timing::freq(), name, fmt, max_mods, max_sites);
    return o.len;
}

#ifndef DP_TEST
void appendFreezesLog(const char *text, size_t len) {
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(path, '\\') : nullptr;
    if (!slash || (size_t)(slash - path) + 32 >= MAX_PATH) return;
    strcpy(slash + 1, "Logs\\ducielperf_freezes.log");
    HANDLE f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(f, text, (DWORD)len, &written, nullptr);
    CloseHandle(f);
}

// DucielPerf_AllocStats(["write"]) -> on (1/nil), freezes measured, the session as text.
// "write": the session also goes to Logs\ducielperf_freezes.log.
int __fastcall luaAllocStats(lua_State L) {
    bool write = lua::gettop(L) >= 1 && lua::isstring(L, 1) && strcmp(lua::tostring(L, 1), "write") == 0;
    fstats::wd::refreshModuleTable();
    static char text[16 * 1024];
    size_t n = sessionText(text, sizeof text, &fstats::wd::moduleLabel, &fstats::wd::formatAddress, 8, 0);
    if (write && g_sess_freezes) {
        static char full[64 * 1024];
        Text o{full, 0, sizeof full};
        SYSTEMTIME st;
        GetLocalTime(&st);
        put(o, "=== %04u-%02u-%02u %02u:%02u:%02u  allocation totals for this session  pid %lu\n", st.wYear,
            st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, (unsigned long)GetCurrentProcessId());
        o.len += sessionText(full + o.len, sizeof full - o.len, &fstats::wd::moduleLabel, &fstats::wd::formatAddress,
                             30, 40);
        put(o, "\n");
        appendFreezesLog(full, o.len);
    }
    if (g_on) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    lua::pushnumber(L, g_sess_freezes);
    lua::pushstring(L, n ? text : "");
    return 3;
}
#endif

} // namespace

bool setOn(bool on) {
    if (on == g_on) return true;
    if (on) {
        if (!g_meminfo)
            g_meminfo = (MemInfoFn)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
        refreshSys();
        readMem(&g_faults0, &g_commit0);
        g_cur.clear();
        g_armed = false;
    }
    bool ok = applyHooks(on);
    if (on && !ok) {
        applyHooks(false);
        LOG("allocstats: hooks failed, left off");
        return false;
    }
    g_on = on;
    LOG("allocstats: %s (%ld Windows / C runtime modules skipped when looking for the caller)", on ? "on" : "off",
        (long)g_nsys);
    return true;
}

int isOn() { return g_on; }

void arm(int64_t frame_start) {
    if (!g_on || g_armed) return;
    (void)frame_start;
    g_armed_at = timing::now();
    g_armed = true;
}

void frameEnd(bool slow, int64_t frame_start, int64_t frame_end) {
    if (!g_on) return;
    uint32_t faults;
    uint64_t commit;
    readMem(&faults, &commit);
    if (slow) {
        memcpy(&g_slow.t, &g_cur, sizeof g_cur);
        g_slow.armed_ms = g_armed ? timing::ms(g_armed_at > frame_start ? g_armed_at - frame_start : 0) : -1;
        g_slow.faults = faults - g_faults0;
        g_slow.commit_delta = (int64_t)commit - (int64_t)g_commit0;
        MemoryBarrier();
        g_slow.start = frame_start;
    }
    (void)frame_end;
    g_cur.clear();
    g_armed = false;
    g_faults0 = faults;
    g_commit0 = commit;
}

size_t formatFreeze(char *out, size_t cap, int64_t frame_start, double frame_ms, ModuleNameFn name, FormatAddrFn fmt) {
    if (!g_on || !cap) return 0;
    Text o{out, 0, cap};
    out[0] = 0;
    if (g_slow.start != frame_start) {
        put(o, "allocations (allocstats): not recorded for this frame (switched on during it?)\n");
        return o.len;
    }
    refreshSys();
    char title[300];
    if (g_slow.armed_ms >= 0)
        snprintf(title, sizeof title,
                 "allocations (allocstats, main thread; virtual memory over the whole frame, heap and SMemAlloc from "
                 "%.0f ms; paths nest: smem > heap > vcommit, times inclusive): %u page faults, commit %+.1f MB",
                 g_slow.armed_ms, g_slow.faults, (double)g_slow.commit_delta / 1048576.0);
    else
        snprintf(title, sizeof title,
                 "allocations (allocstats, main thread; virtual memory over the whole frame, heap and SMemAlloc not "
                 "measured: not armed in time; times inclusive): %u page faults, commit %+.1f MB",
                 g_slow.faults, (double)g_slow.commit_delta / 1048576.0);
    formatSection(o, title, g_slow.t, timing::freq(), name, fmt, 10, 12);

    g_session.merge(g_slow.t);
    g_sess_freezes++;
    g_sess_ms += frame_ms;
    if (g_slow.armed_ms >= 0 && frame_ms > g_slow.armed_ms) g_sess_alloc_ms += frame_ms - g_slow.armed_ms;
    g_sess_faults += g_slow.faults;
    put(o, "alloc session so far: %u freezes, %.1f s; ", g_sess_freezes, g_sess_ms / 1000.0);
    putTotals(o, g_session.tot, timing::freq());
    put(o, "\n");
    return o.len;
}

#ifndef DP_TEST
void registerLua() { lua::registerFunction("DucielPerf_AllocStats", &luaAllocStats); }
#else
void registerLua() {}
void testSetStormTargets(uintptr_t a, uintptr_t r) {
    g_smem_alloc_addr = a;
    g_smem_realloc_addr = r;
}
void testRecord(uint8_t path, uint8_t flags, uint32_t site, uint32_t via, uint64_t bytes, int64_t ticks) {
    g_cur.add(path, flags, site, via, 1, bytes, ticks);
}
size_t testSessionText(char *out, size_t cap, ModuleNameFn name, FormatAddrFn fmt) {
    return sessionText(out, cap, name, fmt, 30, 40);
}
#endif

} // namespace allocstats
