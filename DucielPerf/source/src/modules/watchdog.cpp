// Freeze watchdog: when a frame runs long, sample where the main thread is.
//
// A background thread watches the frame start time published by the SceneEnd
// hook (framestats.cpp). Once the current frame has lasted half the threshold
// it samples the main thread every SAMPLE_MS until the frame ends:
//   SuspendThread -> GetThreadContext -> copy EIP, the return-address-like
//   values on the stack and the running Lua function -> ResumeThread
// While the main thread is suspended the watchdog only reads memory (direct
// reads of the main thread's stack, ReadProcessMemory for everything else)
// into preallocated buffers: no allocation, no locks, no logging, so it can't
// deadlock on a lock the main thread holds.
//
// If the frame reached the threshold, a report goes to
// Logs\ducielperf_freezes.log: the frame's counters (when counting is on),
// the most sampled code addresses (EIP, then anything on the stack), and the
// Lua functions that were running. Addresses in WoW.exe are virtual
// addresses (base 0x400000), others are module+offset.
//
// 1.2: a frame that does not end is reported while it lasts (HANG_MS: after 4 s, 15 s and
// 60 s, then no more), so a game that is killed leaves its report. "still frozen" in the
// header; on top of the above, the main thread's stack at that moment, in order, and every other
// thread's. The main thread may hold any lock then (heap, loader, C library, our logs), so from
// the first sample to that report nothing takes one: text with crashsafe_text.h, threads and
// modules from the kernel (NtGetNextThread, NtQueryVirtualMemory), files opened beforehand.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
// windows.h first
#include <tlhelp32.h>

#include "../core/core.h"
#include "../core/infolog.h"
#include "allocstats.h"
#include "crashsafe_text.h"
#include "framestats.h"
#include "../core/timing.h"

#ifdef DP_TEST
extern uint32_t g_test_lua_state_ptr;
#endif

namespace fstats {
namespace wd {
namespace {

constexpr uint32_t SAMPLE_MS = 20;
constexpr uint32_t IDLE_POLL_MS = 50;
constexpr uint32_t ALLOC_POLL_MS = 10; // allocstats on: arms its heap timing closer to a third of the threshold
constexpr uint32_t MAX_SAMPLES = 1500; // 30 s at 20 ms
constexpr uint32_t MAX_RET = 48;       // stack candidates kept per sample
constexpr uint32_t STACK_SCAN = 16384; // bytes scanned from ESP
constexpr uint32_t SRC_LEN = 80;
constexpr uint32_t MAX_MODULES = 256;
// 1.2: when a frame that does not end is reported. Loading screens draw their own frames: of
// 11,000 freezes in two months, the longest but one was 6.4 s, and 14 passed 5 s.
#ifdef DP_TEST
constexpr uint32_t HANG_MS[] = {1500, 2500, 3500};
constexpr uint32_t HANG_MIN_SAMPLES = 10;
#else
constexpr uint32_t HANG_MS[] = {4000, 15000, 60000};
constexpr uint32_t HANG_MIN_SAMPLES = 50; // the PC slept, or this thread had no time: not a frozen game
#endif
constexpr int HANG_REPORTS = sizeof HANG_MS / sizeof HANG_MS[0];
#ifdef DP_TEST
const uintptr_t LUA_STATE_PTR = (uintptr_t)&g_test_lua_state_ptr; // tests: stands in for the client global
#else
constexpr uintptr_t LUA_STATE_PTR = 0x00CEEF74; // lua_State* of the game (getContext 0x7040D0)
#endif
constexpr uint32_t DEFAULT_THRESHOLD_MS = 1000;

struct Sample {
    uint32_t eip;
    uint32_t nret;
    uint32_t ret[MAX_RET];
    uint32_t cfunc;  // innermost running C function (0 = none)
    int32_t line;    // current line of the innermost Lua function (-1 unknown)
    int32_t defined; // its linedefined (-1 = no Lua function running)
    char src[SRC_LEN];
};

struct Module {
    uint32_t base, end;
    char name[40];
};

volatile bool g_on;
volatile uint32_t g_gen; // bumped on every on/off: older threads exit
volatile uint32_t g_threshold = DEFAULT_THRESHOLD_MS;
volatile uint32_t g_reports;
// 0.9.65: benchmark mode (setBench): its own threshold and sample interval, polled every ms.
volatile uint32_t g_bench_ms, g_bench_sample_ms;
inline uint32_t threshold_now() { return g_bench_ms ? g_bench_ms : g_threshold; }
HANDLE g_thread;
HANDLE g_main;           // main thread handle
uint32_t g_stack_base;   // main thread stack top (TEB StackBase)
Sample *g_samples;       // MAX_SAMPLES
uint32_t *g_stack_copy;  // STACK_SCAN bytes
Module g_mods[MAX_MODULES];
uint32_t g_nmods;

inline int64_t now() { return timing::now(); }
inline int64_t frameStart() { return InterlockedCompareExchange64((volatile LONG64 *)&g_frame_start, 0, 0); }
using timing::ms;

bool safeRead(uint32_t addr, void *out, size_t n) {
    if (addr < 0x10000) return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (const void *)(uintptr_t)addr, out, n, &got) && got == n;
}
bool rd32(uint32_t addr, uint32_t *v) { return safeRead(addr, v, 4); }

// The kernel's own calls, found at the watchdog's start: no heap, loader lock or user32.
typedef LONG(NTAPI *NtGetNextThreadFn)(HANDLE, HANDLE, ACCESS_MASK, ULONG, ULONG, PHANDLE);
typedef LONG(NTAPI *NtQueryVirtualMemoryFn)(HANDLE, PVOID, ULONG, PVOID, ULONG_PTR, ULONG_PTR *);
typedef LONG(NTAPI *NtQueryInformationThreadFn)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef BOOL(WINAPI *IsHungAppWindowFn)(HWND);
NtGetNextThreadFn g_next_thread;
NtQueryVirtualMemoryFn g_query_vm;
NtQueryInformationThreadFn g_query_thread;
IsHungAppWindowFn g_is_hung;
HANDLE g_file = INVALID_HANDLE_VALUE; // Logs\ducielperf_freezes.log, kept open
char g_note[160];                     // setNote
volatile HWND g_window;               // the game's window, last time it was in front

void findKernelCalls() {
    HMODULE nt = GetModuleHandleA("ntdll.dll"), user = GetModuleHandleA("user32.dll");
    g_next_thread = (NtGetNextThreadFn)(void *)GetProcAddress(nt, "NtGetNextThread");
    g_query_vm = (NtQueryVirtualMemoryFn)(void *)GetProcAddress(nt, "NtQueryVirtualMemory");
    g_query_thread = (NtQueryInformationThreadFn)(void *)GetProcAddress(nt, "NtQueryInformationThread");
    g_is_hung = user ? (IsHungAppWindowFn)(void *)GetProcAddress(user, "IsHungAppWindow") : nullptr;
}

void openReportFile() {
    if (g_file != INVALID_HANDLE_VALUE) return;
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(path, '\\') : nullptr;
    if (!slash || (size_t)(slash - path) + 32 >= MAX_PATH) return;
    strcpy(slash + 1, "Logs\\ducielperf_freezes.log");
    g_file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

// ASCII case-insensitive equality (module names).
bool ieq(const char *a, const char *b) {
    for (;; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
        char y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return false;
        if (!x) return true;
    }
}

bool precededByCall(uint32_t ret);

void refreshModules() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32 me;
    me.dwSize = sizeof me;
    uint32_t n = 0;
    for (BOOL ok = Module32First(snap, &me); ok && n < MAX_MODULES; ok = Module32Next(snap, &me)) {
        Module &m = g_mods[n++];
        m.base = (uint32_t)(uintptr_t)me.modBaseAddr;
        m.end = m.base + me.modBaseSize;
        snprintf(m.name, sizeof m.name, "%s", me.szModule);
    }
    CloseHandle(snap);
    g_nmods = n;
}

// Pure reads of the static module table: safe while the main thread is suspended.
const Module *moduleOf(uint32_t a) {
    for (uint32_t i = 0; i < g_nmods; i++)
        if (a >= g_mods[i].base && a < g_mods[i].end) return &g_mods[i];
    return nullptr;
}

// --- Sampling (main thread suspended) -------------------------------------------------

void sampleLua(Sample &s) {
    s.cfunc = 0;
    s.line = -1;
    s.defined = -1;
    s.src[0] = 0;
    uint32_t L, ci, base_ci, end_ci, stack, stack_last;
    if (!rd32(LUA_STATE_PTR, &L) || !rd32(L + 0x14, &ci) || !rd32(L + 0x28, &base_ci) || !rd32(L + 0x24, &end_ci) ||
        !rd32(L + 0x1C, &stack) || !rd32(L + 0x18, &stack_last))
        return;
    if (ci < base_ci || ci > end_ci || (ci - base_ci) % 0x18 != 0) return;
    for (int i = 0; i < 64 && ci > base_ci; i++, ci -= 0x18) {
        uint32_t base, tt, cl, proto;
        uint8_t isC;
        if (!rd32(ci, &base) || base < stack + 16 || base > stack_last) return;
        if (!rd32(base - 16, &tt) || tt != 6 || !rd32(base - 16 + 8, &cl)) continue;
        if (!safeRead(cl + 6, &isC, 1) || !rd32(cl + 0x0C, &proto)) return;
        if (isC) {
            if (!s.cfunc) s.cfunc = proto; // C closure: +0x0C is the lua_CFunction
            continue;
        }
        uint32_t ts, len, linedefined, code, lineinfo, savedpc, line;
        if (!rd32(proto + 0x20, &ts) || !rd32(ts + 0x0C, &len)) return;
        if (len >= SRC_LEN) len = SRC_LEN - 1;
        if (!safeRead(ts + 0x10, s.src, len)) return;
        s.src[len] = 0;
        s.defined = rd32(proto + 0x3C, &linedefined) ? (int32_t)linedefined : 0;
        // The live position: while the function runs (state CI_HASFRAME = 2)
        // the VM keeps it in its own `pc` variable, pointed to by +0x10;
        // savedpc (+0x0C) is only refreshed now and then (currentpc 0x6FBA10).
        uint32_t state, pcp, pc;
        bool live = rd32(ci + 0x08, &state) && (state & 2) && rd32(ci + 0x10, &pcp) && rd32(pcp, &pc);
        if (live) savedpc = pc;
        if ((live || rd32(ci + 0x0C, &savedpc)) && rd32(proto + 0x0C, &code) && rd32(proto + 0x14, &lineinfo) &&
            savedpc > code && (savedpc - code) / 4 < 1000000 && rd32(lineinfo + ((savedpc - code) / 4 - 1) * 4, &line))
            s.line = (int32_t)line;
        return;
    }
}

// 1.2: the modules loaded since refreshModules, without the loader lock: the images mapped in the
// address space (a few thousand regions, some ms).
void addMappedModules() {
    if (!g_query_vm) return;
    static struct {
        USHORT len, max;
        WCHAR *text;
        WCHAR room[MAX_PATH * 2];
    } path;
    MEMORY_BASIC_INFORMATION mi;
    for (uint32_t a = 0x10000; a < 0xFFFE0000 && g_nmods < MAX_MODULES;) {
        if (g_query_vm(GetCurrentProcess(), (PVOID)(uintptr_t)a, 0, &mi, sizeof mi, nullptr) < 0) break;
        uint32_t base = (uint32_t)(uintptr_t)mi.BaseAddress, end = base + (uint32_t)mi.RegionSize;
        if (mi.State == MEM_COMMIT && mi.Type == MEM_IMAGE && mi.AllocationBase == mi.BaseAddress && !moduleOf(base)) {
            uint32_t lfanew, size;
            if (rd32(base + 0x3C, &lfanew) && lfanew < 0x1000 && rd32(base + lfanew + 0x50, &size) &&
                g_query_vm(GetCurrentProcess(), (PVOID)(uintptr_t)base, 2 /* MemoryMappedFilenameInformation */, &path,
                           sizeof path, nullptr) >= 0) {
                uint32_t n = path.len / 2, from = n;
                while (from && path.text[from - 1] != '\\') from--;
                Module &m = g_mods[g_nmods];
                crashsafe::Text name(m.name, sizeof m.name);
                for (uint32_t i = from; i < n; i++) name.c(path.text[i] < 127 ? (char)path.text[i] : '?');
                m.base = base, m.end = base + size;
                g_nmods++;
            }
        }
        if (end <= a) break;
        a = end;
    }
}

bool takeSample(Sample &s) {
    if (SuspendThread(g_main) == (DWORD)-1) return false;
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_CONTROL;
    bool ok = GetThreadContext(g_main, &ctx) != 0;
    if (ok) {
        s.eip = ctx.Eip;
        s.nret = 0;
        uint32_t esp = ctx.Esp;
        if (esp >= 0x10000 && esp < g_stack_base) {
            uint32_t n = g_stack_base - esp;
            if (n > STACK_SCAN) n = STACK_SCAN;
            n &= ~3u;
            if (safeRead(esp, g_stack_copy, n)) {
                for (uint32_t i = 0; i < n / 4 && s.nret < MAX_RET; i++)
                    if (moduleOf(g_stack_copy[i])) s.ret[s.nret++] = g_stack_copy[i];
            }
        }
        sampleLua(s);
    }
    ResumeThread(g_main);
    return ok;
}

// --- Worker threads ----------------------------------------------------------------------
// During a long frame the main thread is often just waiting (loading screen)
// while the game's loader threads or DXVK's compiler threads do the work.
// Threads started in WoW.exe or d3d9.dll are sampled every WORKER_EVERY main
// samples: suspend, read EIP, resume (nothing else while suspended).

constexpr uint32_t MAX_WORKERS = 48;
constexpr uint32_t WORKER_EVERY = 5; // every 100 ms
constexpr uint32_t MAX_WORKER_SAMPLES = 16384;

struct Worker {
    DWORD tid;
    HANDLE h;
    uint32_t start; // thread start address
};
struct WSample {
    uint32_t worker;
    uint32_t eip;
};

Worker g_workers[MAX_WORKERS];
uint32_t g_nworkers;
WSample *g_wsamples; // MAX_WORKER_SAMPLES
uint32_t g_nws;

constexpr DWORD THREAD_RIGHTS = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION;

// The client's code, WoW.exe (tests: the test program).
uint32_t exeBase() {
    static uint32_t base = (uint32_t)(uintptr_t)GetModuleHandleA(nullptr);
    return base;
}

DWORD threadIdOf(HANDLE h) {
    struct {
        LONG status;
        PVOID teb;
        HANDLE pid, tid;
        ULONG_PTR affinity;
        LONG priority, base_priority;
    } b;
    if (g_query_thread(h, 0 /* ThreadBasicInformation */, &b, sizeof b, nullptr) < 0) return 0;
    return (DWORD)(uintptr_t)b.tid;
}

uint32_t threadStart(HANDLE h) {
    uint32_t start = 0;
    g_query_thread(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, nullptr);
    return start;
}

// Calls take(tid, handle, start address) for each other thread of the process but the main one;
// take returns false to have the handle closed.
template <typename Take> void eachThread(Take take) {
    const DWORD self = GetCurrentThreadId();
    HANDLE prev = nullptr, h = nullptr;
    bool close_prev = false;
    while (g_next_thread(GetCurrentProcess(), prev, THREAD_RIGHTS, 0, 0, &h) >= 0) {
        if (close_prev) CloseHandle(prev);
        DWORD tid = threadIdOf(h);
        close_prev = !tid || tid == self || tid == g_main_tid || !take(tid, h, threadStart(h));
        prev = h;
    }
    if (close_prev) CloseHandle(prev);
}

// A thread worth sampling all along a long frame: the game's own and DXVK's.
bool addWorker(DWORD tid, HANDLE h, uint32_t start) {
    const Module *m = moduleOf(start);
    if (g_nworkers >= MAX_WORKERS || !m || (m->base != exeBase() && !ieq(m->name, "d3d9.dll"))) return false;
    g_workers[g_nworkers++] = {tid, h, start};
    return true;
}

void openWorkers() {
    g_nworkers = 0;
    g_nws = 0;
    if (!g_query_thread || !g_wsamples) return;
    if (g_next_thread) {
        eachThread(&addWorker);
        return;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    for (BOOL ok = Thread32First(snap, &te); ok && g_nworkers < MAX_WORKERS; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self || te.th32ThreadID == g_main_tid) continue;
        HANDLE h = OpenThread(THREAD_RIGHTS, FALSE, te.th32ThreadID);
        if (h && !addWorker(te.th32ThreadID, h, threadStart(h))) CloseHandle(h);
    }
    CloseHandle(snap);
}

void sampleWorkers() {
    for (uint32_t i = 0; i < g_nworkers && g_nws < MAX_WORKER_SAMPLES; i++) {
        if (SuspendThread(g_workers[i].h) == (DWORD)-1) continue;
        CONTEXT ctx;
        ctx.ContextFlags = CONTEXT_CONTROL;
        bool ok = GetThreadContext(g_workers[i].h, &ctx) != 0;
        ResumeThread(g_workers[i].h);
        if (ok) g_wsamples[g_nws++] = {i, ctx.Eip};
    }
}

void closeWorkers() {
    for (uint32_t i = 0; i < g_nworkers; i++) CloseHandle(g_workers[i].h);
    g_nworkers = 0;
}

// --- One look at every thread (1.2, the reports written during a freeze) --------------------

constexpr uint32_t MAX_TRACES = 192;
constexpr uint32_t TRACE_RET = 64;       // stack candidates kept per thread, before the call check
constexpr uint32_t TRACE_SHOWN = 14;     // shown for the other threads
constexpr uint32_t TRACE_SHOWN_MAIN = 48;

struct Trace {
    DWORD tid;
    uint32_t start;
    uint32_t regs[8]; // eax ebx ecx edx esi edi ebp esp
    uint32_t eip;
    uint32_t n, ret[TRACE_RET];
    bool shown;
};
packetstats::FrameOps g_hang_ops; // the stuck frame's messages (currentFrame)
Trace g_traces[MAX_TRACES];
uint32_t g_ntraces;

// The thread's registers and the code addresses on its stack, newest first; it runs again
// before they are checked.
bool takeTrace(DWORD tid, HANDLE h, uint32_t start) {
    if (g_ntraces >= MAX_TRACES) return false;
    Trace &t = g_traces[g_ntraces];
    t.tid = tid, t.start = start, t.n = 0, t.shown = false;
    if (SuspendThread(h) == (DWORD)-1) return false;
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    bool ok = GetThreadContext(h, &ctx) != 0;
    uint32_t got = 0;
    if (ok) { // page by page: where this thread's stack ends is not known
        const uint32_t esp = ctx.Esp & ~3u;
        while (got < STACK_SCAN) {
            uint32_t n = 4096 - ((esp + got) & 4095);
            if (n > STACK_SCAN - got) n = STACK_SCAN - got;
            if (!safeRead(esp + got, (uint8_t *)g_stack_copy + got, n)) break;
            got += n;
        }
    }
    ResumeThread(h);
    if (!ok) return false;
    const uint32_t regs[8] = {(uint32_t)ctx.Eax, (uint32_t)ctx.Ebx, (uint32_t)ctx.Ecx, (uint32_t)ctx.Edx,
                              (uint32_t)ctx.Esi, (uint32_t)ctx.Edi, (uint32_t)ctx.Ebp, (uint32_t)ctx.Esp};
    memcpy(t.regs, regs, sizeof regs);
    t.eip = ctx.Eip;
    for (uint32_t i = 0; i < got / 4 && t.n < TRACE_RET; i++)
        if (const Module *m = moduleOf(g_stack_copy[i]))
            if (g_stack_copy[i] - m->base >= 0x1000 /* not a module handle */ && precededByCall(g_stack_copy[i]))
                t.ret[t.n++] = g_stack_copy[i];
    g_ntraces++;
    return false; // the handle is not kept
}

void takeTraces() {
    g_ntraces = 0;
    takeTrace(g_main_tid, g_main, 0);
    if (g_next_thread && g_query_thread) eachThread(&takeTrace);
}

// --- Report (main thread running again) ------------------------------------------------

// Known client functions, for readability ("near X+0x12").
struct Known {
    uint32_t va;
    const char *name;
};
const Known k_known[] = {
    {0x418DB0, "CDataStore_GetUInt16"},     {0x44A310, "LoadTextureFromPath"},
    {0x44A500, "TextureLoadCallback"},      {0x482EA0, "OnWorldUpdate"},
    {0x537AA0, "NetClient_ProcessMessage"}, {0x5A17A0, "SceneEnd"},
    {0x6477C0, "OpenFileWithOptions"},      {0x648460, "ReadFileFromMultipleSources"},
    {0x648620, "LoadFileWithTextureFallback"}, {0x6549A0, "File_FindInArchive"},
    {0x654DD0, "CheckFileExistence"},       {0x661A80, "DecompressData_WithOptions"},
    {0x6F6050, "luaD_precall"},             {0x6FC980, "LuaMemoryRealloc"},
    {0x71D4E0, "loadModelFromFileAsync"},   {0x71D640, "processLoadedModelData"},
};

// Does the instruction just before `ret` look like a call? (filters stale stack data)
bool precededByCall(uint32_t ret) {
    uint8_t b[7];
    if (!safeRead(ret - 7, b, 7)) return true; // unreadable code: keep it
    if (b[2] == 0xE8) return true;                                       // call rel32
    if (b[5] == 0xFF && (b[6] & 0xF8) == 0xD0) return true;              // call reg
    if (b[4] == 0xFF && ((b[5] & 0xF8) == 0x50 || b[5] == 0x14)) return true; // call [reg+d8] / [sib]
    if (b[3] == 0xFF && (b[4] & 0xF8) == 0x50 && (b[4] & 7) == 4) return true; // call [sib+d8]
    if (b[1] == 0xFF && (b[2] == 0x15 || (b[2] & 0xF8) == 0x90)) return true;  // call [abs] / [reg+d32]
    if (b[0] == 0xFF && b[1] == 0x94) return true;                       // call [sib+d32]
    if (b[5] == 0xFF && (b[6] & 0xF8) == 0x10) return true;              // call [reg]
    return false;
}

// Nearest exported function at or below `a` in module m (report time only:
// the main thread is running). Reads the in-memory export directory after
// checking every offset stays inside the image. Returns false when the
// module has no export within MAX_EXPORT_DIST below `a`.
constexpr uint32_t MAX_EXPORT_DIST = 0x2000;
bool exportName(const Module &m, uint32_t a, const char **name, uint32_t *off) {
    uint32_t size = m.end - m.base;
    auto in = [&](uint32_t rva, uint32_t len) { return rva < size && len <= size - rva; };
    uint32_t lfanew;
    if (!rd32(m.base + 0x3C, &lfanew) || !in(lfanew, 0x78 + 8)) return false;
    uint32_t dir_rva, dir_size;
    if (!rd32(m.base + lfanew + 0x78, &dir_rva) || !rd32(m.base + lfanew + 0x7C, &dir_size) || !dir_rva ||
        !in(dir_rva, 40))
        return false;
    const uint8_t *img = (const uint8_t *)(uintptr_t)m.base;
    const uint32_t *dir = (const uint32_t *)(img + dir_rva);
    uint32_t nfuncs = dir[5], nnames = dir[6], funcs = dir[7], names = dir[8], ords = dir[9];
    if (!in(funcs, nfuncs * 4) || !in(names, nnames * 4) || !in(ords, nnames * 2)) return false;
    const uint32_t *f = (const uint32_t *)(img + funcs);
    const uint32_t *nm = (const uint32_t *)(img + names);
    const uint16_t *od = (const uint16_t *)(img + ords);
    uint32_t target = a - m.base, best = 0xFFFFFFFF, best_rva = 0;
    for (uint32_t i = 0; i < nnames; i++) {
        uint16_t o = od[i];
        if (o >= nfuncs) continue;
        uint32_t rva = f[o];
        if (rva <= target && (best == 0xFFFFFFFF || rva > best_rva) && !(rva >= dir_rva && rva < dir_rva + dir_size)) {
            best = i;
            best_rva = rva;
        }
    }
    if (best == 0xFFFFFFFF || target - best_rva > MAX_EXPORT_DIST || !in(nm[best], 1)) return false;
    *name = (const char *)(img + nm[best]);
    *off = target - best_rva;
    return true;
}

void formatAddr(char *out, size_t n, uint32_t a) {
    const Module *m = moduleOf(a);
    const char *ename;
    uint32_t eoff;
    if (m && m->base == 0x400000) {
        const Known *best = nullptr;
        for (const Known &k : k_known)
            if (k.va <= a && a - k.va < 0x800 && (!best || k.va > best->va)) best = &k;
        if (best) crashsafe::format(out, (uint32_t)n, "WoW.exe 0x%06X  (%s+0x%X)", a, best->name, a - best->va);
        else crashsafe::format(out, (uint32_t)n, "WoW.exe 0x%06X", a);
    } else if (m && exportName(*m, a, &ename, &eoff)) {
        crashsafe::format(out, (uint32_t)n, "%s+0x%X  (%.60s+0x%X)", m->name, a - m->base, ename, eoff);
    } else if (m) {
        crashsafe::format(out, (uint32_t)n, "%s+0x%X", m->name, a - m->base);
    } else {
        crashsafe::format(out, (uint32_t)n, "0x%08X", a);
    }
}

// Module name of an address, WoW.exe's Lua VM range apart (allocstats report).
void moduleLabelOf(char *out, size_t n, uint32_t a) {
    const Module *m = moduleOf(a);
    if (!m) crashsafe::format(out, (uint32_t)n, "?");
    else if (m->base == 0x400000 && a >= 0x6F0000 && a < 0x704000) crashsafe::format(out, (uint32_t)n, "WoW.exe (Lua)");
    else crashsafe::format(out, (uint32_t)n, "%s", m->name);
}

// --- Categories: where a thread's time went, from one EIP ----------------------------

enum Category {
    CAT_WAIT,      // sleeping or waiting on an event/lock
    CAT_FILE,      // file system calls
    CAT_VMEM,      // virtual memory calls
    CAT_LUA,       // WoW.exe Lua VM, compiler, GC, allocator (approximate range)
    CAT_LUALIB,    // WoW.exe Lua standard library (string, table, ...)
    CAT_WOW,       // rest of WoW.exe
    CAT_DXVK,      // d3d9.dll (DXVK)
    CAT_KERNEL,    // other ntdll / kernel32 / kernelbase
    CAT_MODULE,    // another DLL (named in the report)
    CAT_UNKNOWN,
    CAT_COUNT
};
const char *const k_cat_names[CAT_COUNT] = {"waiting / sleeping", "file I/O", "virtual memory",
                                            "Lua VM, compiler, GC (WoW.exe)", "Lua string/table library (WoW.exe)",
                                            "WoW.exe (engine)", "DXVK (d3d9.dll)", "Windows (other)", "other DLLs",
                                            "unknown"};

bool hasAny(const char *s, const char *const *words) {
    for (; *words; words++)
        if (strstr(s, *words)) return true;
    return false;
}

Category categorize(uint32_t a, const Module **mod_out) {
    const Module *m = moduleOf(a);
    *mod_out = m;
    if (!m) return CAT_UNKNOWN;
    if (m->base == 0x400000) {
        if (a >= 0x6F0000 && a < 0x704000) return CAT_LUA;
        if (a >= 0x7F8000 && a < 0x800000) return CAT_LUALIB;
        return CAT_WOW;
    }
    if (ieq(m->name, "d3d9.dll")) return CAT_DXVK;
    bool sys = ieq(m->name, "ntdll.dll") || ieq(m->name, "kernel32.dll") ||
               ieq(m->name, "kernelbase.dll") || ieq(m->name, "win32u.dll");
    if (!sys) return CAT_MODULE;
    const char *name;
    uint32_t off;
    if (!exportName(*m, a, &name, &off)) return CAT_KERNEL;
    static const char *const wait[] = {"Delay", "Wait", "Sleep", "RemoveIoCompletion", "UserGetMessage",
                                       "UserMsgWait", "AlertThread", nullptr};
    static const char *const file[] = {"ReadFile", "WriteFile", "CreateFile", "OpenFile", "Close", "DirectoryFile",
                                       "InformationFile", "AttributesFile", "FlushBuffersFile", "DeviceIoControl",
                                       nullptr};
    static const char *const vmem[] = {"VirtualMemory", "MapViewOfSection", "UnmapViewOfSection", nullptr};
    if (hasAny(name, wait)) return CAT_WAIT;
    if (hasAny(name, file)) return CAT_FILE;
    if (hasAny(name, vmem)) return CAT_VMEM;
    return CAT_KERNEL;
}

// Category histogram plus, for "other DLLs", a per-module count.
struct CatSummary {
    uint32_t cat[CAT_COUNT];
    const Module *mods[24];
    uint32_t mod_n[24];
    uint32_t nmods;
    void add(uint32_t eip) {
        const Module *m;
        Category c = categorize(eip, &m);
        cat[c]++;
        if (c != CAT_MODULE) return;
        for (uint32_t i = 0; i < nmods; i++)
            if (mods[i] == m) {
                mod_n[i]++;
                return;
            }
        if (nmods < 24) {
            mods[nmods] = m;
            mod_n[nmods++] = 1;
        }
    }
};

struct Count {
    uint32_t key;
    uint32_t n;
};

// Small counting table (linear search; at most a few thousand distinct keys).
struct Counts {
    Count *c;
    uint32_t len, cap;
    void add(uint32_t key) {
        for (uint32_t i = 0; i < len; i++)
            if (c[i].key == key) {
                c[i].n++;
                return;
            }
        if (len < cap) c[len++] = {key, 1};
    }
    void sort() {
        for (uint32_t i = 1; i < len; i++)
            for (uint32_t j = i; j > 0 && c[j].n > c[j - 1].n; j--) {
                Count t = c[j];
                c[j] = c[j - 1];
                c[j - 1] = t;
            }
    }
};

struct Out {
    char *buf;
    size_t len, cap;
    void put(const char *fmt, ...) {
        if (len + 1 >= cap) return;
        crashsafe::Text t(buf + len, (uint32_t)(cap - len));
        va_list ap;
        va_start(ap, fmt);
        t.vf(fmt, ap);
        va_end(ap);
        len += t.n;
    }
};

void putSummary(Out &o, const char *title, const CatSummary &s, uint32_t total) {
    o.put("%s:", title);
    if (!total) {
        o.put(" no samples\n");
        return;
    }
    uint32_t order[CAT_COUNT];
    for (uint32_t i = 0; i < CAT_COUNT; i++) order[i] = i;
    for (uint32_t i = 1; i < CAT_COUNT; i++)
        for (uint32_t j = i; j > 0 && s.cat[order[j]] > s.cat[order[j - 1]]; j--) {
            uint32_t t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    for (uint32_t k = 0; k < CAT_COUNT; k++) {
        uint32_t c = order[k];
        if (!s.cat[c]) break;
        o.put("  %s %u%%", k_cat_names[c], s.cat[c] * 100 / total);
        if (c == CAT_MODULE) {
            o.put(" (");
            for (uint32_t i = 0; i < s.nmods; i++)
                o.put("%s%s %u%%", i ? ", " : "", s.mods[i]->name, s.mod_n[i] * 100 / total);
            o.put(")");
        }
        o.put(";");
    }
    o.put("\n");
}

// Worker threads with work in them, busiest first: category summary and top addresses.
void putWorkers(Out &o) {
    if (!g_nworkers) return;
    struct Busy {
        uint32_t worker, total, busy;
    };
    static Busy busy[MAX_WORKERS];
    uint32_t nb = 0;
    for (uint32_t w = 0; w < g_nworkers; w++) {
        uint32_t total = 0, b = 0;
        const Module *m;
        for (uint32_t i = 0; i < g_nws; i++)
            if (g_wsamples[i].worker == w) {
                total++;
                if (categorize(g_wsamples[i].eip, &m) != CAT_WAIT) b++;
            }
        if (b) busy[nb++] = {w, total, b};
    }
    for (uint32_t i = 1; i < nb; i++)
        for (uint32_t j = i; j > 0 && busy[j].busy > busy[j - 1].busy; j--) {
            Busy t = busy[j];
            busy[j] = busy[j - 1];
            busy[j - 1] = t;
        }
    o.put("other threads (WoW.exe / DXVK threads, every %u ms; %u threads, %u idle the whole time):\n",
          SAMPLE_MS * WORKER_EVERY, g_nworkers, g_nworkers - nb);
    char a[160], title[200];
    static Count top_c[512];
    for (uint32_t k = 0; k < nb && k < 8; k++) {
        const Worker &w = g_workers[busy[k].worker];
        formatAddr(a, sizeof a, w.start);
        crashsafe::format(title, sizeof title, "  thread %lu (started at %s), busy %u%% of %u samples", w.tid, a,
                 busy[k].busy * 100 / busy[k].total, busy[k].total);
        static CatSummary s;
        memset(&s, 0, sizeof s);
        Counts top{top_c, 0, 512};
        for (uint32_t i = 0; i < g_nws; i++)
            if (g_wsamples[i].worker == busy[k].worker) {
                s.add(g_wsamples[i].eip);
                top.add(g_wsamples[i].eip);
            }
        putSummary(o, title, s, busy[k].total);
        top.sort();
        for (uint32_t i = 0; i < top.len && i < 4; i++) {
            formatAddr(a, sizeof a, top.c[i].key);
            o.put("      %5u %3u%%  %s\n", top.c[i].n, top.c[i].n * 100 / busy[k].total, a);
        }
    }
}

bool sameTrace(const Trace &a, const Trace &b) {
    uint32_t na = a.n < TRACE_SHOWN ? a.n : TRACE_SHOWN, nb = b.n < TRACE_SHOWN ? b.n : TRACE_SHOWN;
    return a.start == b.start && a.eip == b.eip && na == nb && memcmp(a.ret, b.ret, na * 4) == 0;
}

// Every thread's stack at this moment (takeTraces): the main one first, then the others, the
// ones at the same place together.
void putTraces(Out &o) {
    char a[160];
    for (uint32_t i = 0; i < g_ntraces; i++) {
        Trace &t = g_traces[i];
        if (t.shown) continue;
        const bool main = i == 0 && t.tid == g_main_tid;
        if (main) {
            o.put("main thread now, newest first (code addresses on its stack, some may be old):\n");
            o.put("  eax %08X ebx %08X ecx %08X edx %08X esi %08X edi %08X ebp %08X esp %08X\n", t.regs[0], t.regs[1],
                  t.regs[2], t.regs[3], t.regs[4], t.regs[5], t.regs[6], t.regs[7]);
        } else {
            if (i <= 1) o.put("all other threads now (%u), newest first:\n", g_ntraces - i);
            formatAddr(a, sizeof a, t.start);
            o.put("  thread %lu", t.tid);
            for (uint32_t k = i + 1; k < g_ntraces; k++)
                if (sameTrace(t, g_traces[k])) o.put(", %lu", g_traces[k].tid), g_traces[k].shown = true;
            o.put(" (started at %s):\n", a);
        }
        formatAddr(a, sizeof a, t.eip);
        o.put("      at %s\n", a);
        for (uint32_t k = 0; k < t.n && k < (main ? TRACE_SHOWN_MAIN : TRACE_SHOWN); k++) {
            formatAddr(a, sizeof a, t.ret[k]);
            o.put("         %s\n", a);
        }
    }
}

// Samples first .. first + nsamples - 1. hang: 0 the frame ended; 1.. it is still running (the
// hang-th report of it): nothing here may wait for the main thread.
void writeReport(uint32_t first, uint32_t nsamples, double freeze_ms, bool have_frame, const Frame &frame,
                 double sampled_from_ms, int64_t frame_start, int hang) {
    static char buf[192 * 1024];
    const Sample *const samples = g_samples + first;
    static Count eip_c[4096], stack_c[8192], lua_c[1024];
    Out o{buf, 0, sizeof buf};
    Counts eips{eip_c, 0, 4096}, stacks{stack_c, 0, 8192}, luas{lua_c, 0, 1024};

    SYSTEMTIME st;
    GetLocalTime(&st);
    // 0.9.38: process id and character, so reports from several clients sharing the file can be told apart.
    const char *who = infolog::characterName();
    char still[64] = "";
    if (hang) crashsafe::format(still, sizeof still, "still frozen, report %d of %d; ", hang, HANG_REPORTS);
    o.put("=== %04u-%02u-%02u %02u:%02u:%02u  frame %.0f ms  (%s%u samples every %u ms from %.0f ms; threshold %u ms)  "
          "pid %lu%s%s\n",
          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, freeze_ms, still, nsamples,
          g_bench_ms ? g_bench_sample_ms : SAMPLE_MS, sampled_from_ms, threshold_now(),
          (unsigned long)GetCurrentProcessId(), who[0] ? "  " : "", who);
    if (!hang && have_frame && g_slow_note[0]) o.put("%s\n", g_slow_note); // 0.9.65: e.g. the benchmark's replay time
    if (hang && g_note[0]) o.put("last replay step: %s\n", g_note);

    if (have_frame && g_counting) {
        o.put(hang ? "frame counters (inclusive, calls that ended):" : "frame counters (inclusive):");
        bool any = false;
        for (int i = 0; i < COUNTER_COUNT; i++) {
            const Slot &s = frame.c[i];
            if (!s.calls) continue;
            any = true;
            o.put("  %s %.1f ms/%u", k_counter_names[i], ms(s.ticks), s.calls);
            if (s.bytes) o.put("/%.0f KB", (double)s.bytes / 1024.0);
        }
        o.put(any ? "\n" : " none\n");
        if (frame.c[PACKET].calls) { // 0.9.48: which server messages
            char ops[1024];
            if (hang) formatOps(g_hang_ops, ops, sizeof ops, 8);
            else formatSlowOps(ops, sizeof ops);
            if (ops[0]) o.put("server messages (by opcode): %s\n", ops);
        }
    } else {
        o.put("frame counters: off (DucielPerf_FrameStats(1) or framestats=1 in ducielperf.cfg)\n");
    }

    // Pack Lua function identity into a key: index of the first sample with the same text.
    for (uint32_t i = 0; i < nsamples; i++) {
        const Sample &s = samples[i];
        eips.add(s.eip);
        // count each stack address once per sample
        for (uint32_t r = 0; r < s.nret; r++) {
            uint32_t a = s.ret[r];
            bool dup = false;
            for (uint32_t q = 0; q < r && !dup; q++) dup = s.ret[q] == a;
            if (!dup && precededByCall(a)) stacks.add(a);
        }
        uint32_t key = i;
        for (uint32_t j = 0; j < i; j++) {
            const Sample &p = samples[j];
            if (p.defined == s.defined && p.line == s.line && p.cfunc == s.cfunc && strcmp(p.src, s.src) == 0) {
                key = j;
                break;
            }
        }
        luas.add(key);
    }
    eips.sort();
    stacks.sort();
    luas.sort();

    char a[160];
    static CatSummary main_sum;
    memset(&main_sum, 0, sizeof main_sum);
    for (uint32_t i = 0; i < nsamples; i++) main_sum.add(samples[i].eip);
    putSummary(o, "main thread time by category", main_sum, nsamples);

    o.put("main thread at (EIP):\n");
    for (uint32_t i = 0; i < eips.len && i < 12; i++) {
        formatAddr(a, sizeof a, eips.c[i].key);
        o.put("  %5u %3u%%  %s\n", eips.c[i].n, eips.c[i].n * 100 / nsamples, a);
    }
    o.put("on the stack (callers, inclusive):\n");
    for (uint32_t i = 0; i < stacks.len && i < 25; i++) {
        formatAddr(a, sizeof a, stacks.c[i].key);
        o.put("  %5u %3u%%  %s\n", stacks.c[i].n, stacks.c[i].n * 100 / nsamples, a);
    }
    o.put("Lua:\n");
    for (uint32_t i = 0; i < luas.len && i < 12; i++) {
        const Sample &s = samples[luas.c[i].key];
        o.put("  %5u %3u%%  ", luas.c[i].n, luas.c[i].n * 100 / nsamples);
        if (s.defined < 0) o.put("(no Lua function running)");
        else {
            char src[SRC_LEN];
            uint32_t k = 0;
            for (; s.src[k] && k < SRC_LEN - 1; k++) src[k] = (s.src[k] >= 32 && s.src[k] < 127) ? s.src[k] : '?';
            src[k] = 0;
            o.put("%s:%d (function at line %d)", src, s.line, s.defined);
        }
        if (s.cfunc) {
            formatAddr(a, sizeof a, s.cfunc);
            o.put("  in C function %s", a);
        }
        o.put("\n");
    }
    putWorkers(o);
    if (hang) putTraces(o);
    // 1.0.1: who allocated memory in this frame (setting allocstats)
    if (!hang && allocstats::isOn() && o.len + 1 < o.cap)
        o.len += allocstats::formatFreeze(o.buf + o.len, o.cap - o.len, frame_start, freeze_ms, &moduleLabelOf,
                                          &formatAddr);
    o.put("\n");

    if (g_file == INVALID_HANDLE_VALUE) return;
    DWORD written;
    WriteFile(g_file, buf, (DWORD)o.len, &written, nullptr);
    if (hang) { // the next thing may be a killed process, or the PC's reset button
        FlushFileBuffers(g_file);
        crashsafe::format(still, sizeof still, "%.0f s", freeze_ms / 1000);
        crashsafe::format(buf, sizeof buf, "freeze: the game has been frozen for %s (report %d of %d in "
                          "ducielperf_freezes.log)%s%s", still, hang, HANG_REPORTS,
                          g_note[0] ? "; last replay step: " : "", g_note);
        infolog::direct(buf);
        return;
    }
    g_reports = g_reports + 1;
    LOG("watchdog: frame of %.0f ms reported to ducielperf_freezes.log", freeze_ms);
    infolog::event("freeze: frame of %.0f ms (report in ducielperf_freezes.log)", freeze_ms);
}

// --- Thread ------------------------------------------------------------------------

bool openMainThread() {
    if (g_main) return true;
    DWORD tid = g_main_tid;
    if (!tid) return false;
    g_main = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!g_main) {
        LOG("watchdog: OpenThread failed (%lu)", GetLastError());
        return false;
    }
    return true;
}

// A minimized client may stop rendering: its "frame" never ends. A client
// that isn't the active window throttles itself to ~4 FPS (~260 ms frames),
// which would be reported every frame with a low threshold: skip both.
bool gameMinimized() {
#ifdef DP_TEST // the test is a console program: no window of its own
    return false;
#else // the windows are not enumerated: that takes the heap (1.2)
    DWORD pid = 0;
    HWND fg = GetForegroundWindow();
    if (!fg || !GetWindowThreadProcessId(fg, &pid) || pid != GetCurrentProcessId()) return true;
    g_window = fg;
    return IsIconic(fg) != 0;
#endif
}

// The client's window, when it was never in front (started minimized or behind another one).
void findWindow() {
    const wchar_t *const classes[] = {L"GxWindowClassD3d", L"GxWindowClassOpenGl"};
    for (const wchar_t *cls : classes)
        for (HWND w = nullptr; (w = FindWindowExW(nullptr, w, cls, nullptr)) != nullptr;) {
            DWORD pid = 0;
            if (GetWindowThreadProcessId(w, &pid) && pid == GetCurrentProcessId()) {
                g_window = w;
                return;
            }
        }
}

// 1.2: is a frame of seconds a frozen game, the window in front or not (Windows puts its own
// "not responding" window in front of a frozen one, and the player goes to the task manager)?
// Not when the window is minimized and still answers: a client that stopped drawing.
bool looksFrozen() {
    HWND w = g_window;
    return !w || !IsIconic(w) || (g_is_hung && g_is_hung(w));
}

DWORD WINAPI watchdogThread(void *param) {
    const uint32_t gen = (uint32_t)(uintptr_t)param;
    findKernelCalls();
    exeBase();
    openReportFile();
    infolog::openDirect();
    refreshModules();
    while (g_gen == gen) {
        const uint32_t bench = g_bench_ms;
        const bool allocs = allocstats::isOn() != 0;
        Sleep(bench ? 1 : allocs ? ALLOC_POLL_MS : IDLE_POLL_MS);
        if (!g_main_tid || !g_stack_base || !openMainThread()) continue;
        int64_t start = frameStart();
        double elapsed = ms(now() - start);
        const uint32_t threshold = threshold_now(), sample_ms = bench ? g_bench_sample_ms : SAMPLE_MS;
        // 1.0.1: allocstats times the heap and SMemAlloc from a third of the threshold on.
        if (allocs && elapsed >= threshold / 3.0) allocstats::arm(start);
        if (elapsed < threshold / 2.0) continue;
        // Not in front: its slow frames are not reported, but a frame of seconds is looked at.
        const bool away = gameMinimized();
        if (away && (bench || elapsed < HANG_MS[0] / 2.0)) continue;
        if (!g_window) findWindow();

        // Long frame in progress: sample until it ends (or stop sampling when
        // the buffer is full or the window gets minimized).
        double sampled_from = elapsed;
        uint32_t n = 0, tick = 0, taken = 0;
        bool minimized = false;
        int hang = 0;            // reports written while it lasts
        uint32_t reported = 0;   // samples already in one
        openWorkers();
        while (g_gen == gen && frameStart() == start) {
            const double so_far = ms(now() - start);
            bool sampling = n < MAX_SAMPLES && (!minimized || so_far >= HANG_MS[0] / 2.0);
            if (sampling && takeSample(g_samples[n])) n++, taken++;
            if (sampling && tick++ % WORKER_EVERY == 0) sampleWorkers();
            if (n % 25 == 0 && !away && gameMinimized()) minimized = true;
            if (!bench && hang < HANG_REPORTS && so_far >= HANG_MS[hang] && taken >= HANG_MIN_SAMPLES && looksFrozen() &&
                frameStart() == start) {
                // The samples since the last report; all of them again once the buffer is full.
                uint32_t from = n - reported >= HANG_MIN_SAMPLES ? reported : 0;
                static Frame frame;
                currentFrame(frame, g_hang_ops);
                addMappedModules();
                takeTraces();
                writeReport(from, n - from, so_far, true, frame, sampled_from, start, ++hang);
                reported = n;
            }
            Sleep(sampling ? sample_ms : bench ? 1 : IDLE_POLL_MS);
        }
        int64_t end_t = frameStart();
        double frame_ms = ms(end_t - start);
        if (hang && g_gen == gen) infolog::event("freeze over: the game goes on after %.1f s", frame_ms / 1000);
        if (g_gen != gen || ((away || minimized) && !hang) || frame_ms < threshold || n == 0) {
            closeWorkers();
            continue;
        }

        // The SceneEnd hook copies the slow frame's counters before publishing the new frame start.
        bool have_frame = g_slow_frame_start == start;
        Frame frame = g_slow_frame;
        writeReport(0, n, frame_ms, have_frame, frame, sampled_from, start, 0);
        closeWorkers();
        refreshModules(); // modules may have been loaded since
    }
    return 0;
}

} // namespace

// Called on the main thread from onFrameEnd's first call (framestats.cpp).
void captureMainThread() {
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    g_stack_base = (uint32_t)(uintptr_t)tib->StackBase;
}

bool setEnabled(bool on, uint32_t threshold_ms) {
    if (threshold_ms < 100) threshold_ms = 100;
    g_threshold = threshold_ms;
    if (on == g_on) return true;
    if (on) {
        if (!g_samples) {
            g_samples = (Sample *)VirtualAlloc(nullptr, sizeof(Sample) * MAX_SAMPLES, MEM_COMMIT | MEM_RESERVE,
                                               PAGE_READWRITE);
            g_stack_copy = (uint32_t *)VirtualAlloc(nullptr, STACK_SCAN, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            g_wsamples = (WSample *)VirtualAlloc(nullptr, sizeof(WSample) * MAX_WORKER_SAMPLES,
                                                 MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            if (!g_samples || !g_stack_copy) {
                LOG("watchdog: buffer allocation failed");
                return false;
            }
        }
        uint32_t gen = g_gen + 1;
        g_gen = gen;
        g_thread = CreateThread(nullptr, 0, &watchdogThread, (void *)(uintptr_t)gen, 0, nullptr);
        if (!g_thread) {
            LOG("watchdog: CreateThread failed (%lu)", GetLastError());
            return false;
        }
    } else {
        g_gen = g_gen + 1;
        // Don't wait on the thread here (this may run under the loader lock);
        // it exits within one poll interval.
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    g_on = on;
    LOG("watchdog: %s (threshold %u ms)", on ? "on" : "off", g_threshold);
    return true;
}

void setBench(uint32_t threshold_ms, uint32_t sample_ms) {
    g_bench_sample_ms = sample_ms < 1 ? 1 : sample_ms > SAMPLE_MS ? SAMPLE_MS : sample_ms;
    g_bench_ms = threshold_ms;
    LOG("watchdog: benchmark mode %s (frames of %u ms or more, sampled every %u ms)", threshold_ms ? "on" : "off",
        threshold_ms, (unsigned)g_bench_sample_ms);
}

void setNote(const char *text) {
    uint32_t i = 0;
    for (; text[i] && i < sizeof g_note - 1; i++) g_note[i] = text[i];
    g_note[i] = 0; // read while it is written: at worst a line half old, half new (the last byte stays 0)
}

bool enabled() { return g_on; }
uint32_t threshold() { return threshold_now(); }
uint32_t reportCount() { return g_reports; }

// For other diagnostics (guidstats): the module table and the address names of the reports.
void refreshModuleTable() { refreshModules(); }
bool isModuleAddress(uint32_t a) { return moduleOf(a) != nullptr; }
void formatAddress(char *out, size_t n, uint32_t a) { formatAddr(out, n, a); }
void moduleLabel(char *out, size_t n, uint32_t a) { moduleLabelOf(out, n, a); }

} // namespace wd
} // namespace fstats
