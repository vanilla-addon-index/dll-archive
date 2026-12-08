// OS scheduling settings applied at DLL start (see ossched_core.h for the
// logic and what VanillaFixes already does). One ducielperf.cfg key each,
// restart to change; every decision is logged to Logs\ducielperf.log.
//
//   os_pcores=1      main thread on performance cores (hybrid CPUs only)
//   os_nothrottle=1  no power throttling / EcoQoS (process and main thread)
//   os_timer=1       timeBeginPeriod(1): 0 off, 1 unless VanillaFixes, 2 always
//   os_mmcss=0       MMCSS "Games" on the main thread
//   os_wsmin_mb=0    working-set floor in MB (0 = off)
//
// Thread settings go on the main thread. At DLL start that is the thread
// running DllMain when it is the process's first thread (the case with
// VanillaFixes' dlls.txt); otherwise, and always for MMCSS (it applies to
// the calling thread and needs avrt.dll, not loaded under the loader lock),
// they are applied at the first frame (SceneEnd, main thread). The first
// frame also logs the state as Windows reports it then, after VanillaFixes'
// own calls.
#include "ossched.h"

#include <windows.h>
#include <tlhelp32.h>
#ifdef __GNUC__
#include <cpuid.h>
#endif

#include "../core/core.h"
#include "ossched_core.h"

namespace ossched {
namespace {

int g_key_pcores, g_key_nothrottle, g_key_timer, g_key_mmcss, g_key_wsmin;
bool g_vf;              // VfPatcher.dll loaded
DWORD g_start_tid;      // thread that ran DllMain
DWORD g_thread_tid;     // thread the thread settings were applied to (0: not yet)
bool g_first_frame_done = true;
bool g_timer_applied;
HANDLE g_mmcss;

// Win10+ functions, looked up at run time (also keeps the DLL loading on older Windows).
typedef BOOL(WINAPI *GetSystemCpuSetInformationFn)(void *, ULONG, PULONG, HANDLE, ULONG);
typedef BOOL(WINAPI *SetThreadSelectedCpuSetsFn)(HANDLE, const ULONG *, ULONG);
typedef BOOL(WINAPI *GetCpuSetsFn)(HANDLE, PULONG, ULONG, PULONG); // Get{Thread,Process}*CpuSets
typedef BOOL(WINAPI *SetProcessInformationFn)(HANDLE, int, void *, DWORD);
typedef BOOL(WINAPI *SetThreadInformationFn)(HANDLE, int, void *, DWORD);
typedef LONG(NTAPI *NtQueryTimerResolutionFn)(PULONG, PULONG, PULONG);
typedef UINT(WINAPI *TimePeriodFn)(UINT);
typedef HANDLE(WINAPI *AvSetFn)(LPCWSTR, LPDWORD);
typedef BOOL(WINAPI *AvRevertFn)(HANDLE);

constexpr int PROCESS_POWER_THROTTLING = 4; // PROCESS_INFORMATION_CLASS ProcessPowerThrottling
constexpr int THREAD_POWER_THROTTLING = 3;  // THREAD_INFORMATION_CLASS ThreadPowerThrottling
struct PowerThrottlingState {
    ULONG Version, ControlMask, StateMask;
};

template <typename F> F k32(const char *name) {
    return (F)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), name);
}

const char *className(const Topology &t, int c) {
    if (!t.hybrid()) return "";
    if (c == (t.top < MAX_CLASSES ? t.top : MAX_CLASSES - 1)) return " (P-cores)";
    return c == 0 ? " (E-cores)" : " (efficiency)";
}

// --- Topology -----------------------------------------------------------------------------

constexpr int MAX_SETS = 256;
CpuSet g_sets[MAX_SETS];
int g_nsets;
Topology g_topo;

void readTopology() {
    char brand[49] = {};
#ifdef __GNUC__
    unsigned r[12];
    if (__get_cpuid_max(0x80000000, nullptr) >= 0x80000004) {
        for (unsigned i = 0; i < 3; i++) __get_cpuid(0x80000002 + i, &r[i * 4], &r[i * 4 + 1], &r[i * 4 + 2], &r[i * 4 + 3]);
        memcpy(brand, r, 48);
    }
#endif
    for (int i = 47; i >= 0 && (brand[i] == ' ' || !brand[i]); i--) brand[i] = 0;
    const char *b = brand;
    while (*b == ' ') b++;

    auto getInfo = k32<GetSystemCpuSetInformationFn>("GetSystemCpuSetInformation");
    if (!getInfo) {
        LOG("ossched: cpu %s: no CPU set API (Windows older than 10)", *b ? b : "?");
        return;
    }
    ULONG len = 0;
    getInfo(nullptr, 0, &len, GetCurrentProcess(), 0);
    uint8_t *buf = len ? (uint8_t *)HeapAlloc(GetProcessHeap(), 0, len) : nullptr;
    if (!buf || !getInfo(buf, len, &len, GetCurrentProcess(), 0)) {
        LOG("ossched: cpu %s: GetSystemCpuSetInformation failed (%lu)", *b ? b : "?", GetLastError());
        if (buf) HeapFree(GetProcessHeap(), 0, buf);
        return;
    }
    g_nsets = parseCpuSets(buf, len, g_sets, MAX_SETS);
    HeapFree(GetProcessHeap(), 0, buf);
    g_topo = summarize(g_sets, g_nsets);

    char line[256];
    int o = 0;
    for (int c = MAX_CLASSES - 1; c >= 0; c--)
        if (g_topo.logicalByClass[c])
            o += wsprintfA(line + o, "%sclass %d: %d cores/%d threads%s", o ? ", " : "", c, g_topo.coresByClass[c],
                           g_topo.logicalByClass[c], className(g_topo, c));
    LOG("ossched: cpu %s: %d cores, %d logical, %s; %s", *b ? b : "?", g_topo.cores, g_topo.logical,
        g_topo.hybrid() ? "hybrid" : "not hybrid (one efficiency class)", o ? line : "no CPU sets");
}

// --- Process settings (DLL start) -----------------------------------------------------------

void applyProcessThrottling() {
    if (!g_key_nothrottle) {
        LOG("ossched: os_nothrottle=0: power throttling left to Windows");
        return;
    }
    uint32_t bits = processThrottleBits(g_key_nothrottle, g_vf);
    if (!bits) {
        LOG("ossched: process power throttling: after VanillaFixes' own calls, checked at the first frame");
        return;
    }
    auto set = k32<SetProcessInformationFn>("SetProcessInformation");
    PowerThrottlingState s = {1, bits, 0}; // control these bits, state off = never throttle
    if (set && set(GetCurrentProcess(), PROCESS_POWER_THROTTLING, &s, sizeof s))
        LOG("ossched: process power throttling off (EXECUTION_SPEED, IGNORE_TIMER_RESOLUTION)");
    else
        LOG("ossched: process power throttling: SetProcessInformation failed (%lu)", set ? GetLastError() : 0ul);
}

ULONG timerResolution() { // current, 100 ns units; 0 if unknown
    auto q = (NtQueryTimerResolutionFn)(void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryTimerResolution");
    ULONG mx = 0, mn = 0, cur = 0;
    if (!q || q(&mx, &mn, &cur) != 0) return 0;
    return cur;
}

TimePeriodFn winmm(const char *name) {
    HMODULE m = GetModuleHandleA("winmm.dll"); // loaded by WoW.exe and VanillaFixes
    if (!m) m = LoadLibraryA("winmm.dll");
    return m ? (TimePeriodFn)(void *)GetProcAddress(m, name) : nullptr;
}

void applyTimer() {
    ULONG before = timerResolution();
    switch (timerAction(g_key_timer, g_vf)) {
    case TIMER_OFF:
        LOG("ossched: os_timer=0: timer resolution not requested (system now %lu.%04lu ms)", before / 10000,
            before % 10000);
        return;
    case TIMER_SKIP_VF:
        LOG("ossched: timer resolution: left to VanillaFixes (it asks for 0.5 ms; system now %lu.%04lu ms)",
            before / 10000, before % 10000);
        return;
    case TIMER_APPLY:
        break;
    }
    auto begin = winmm("timeBeginPeriod");
    if (begin && begin(1) == 0 /* TIMERR_NOERROR */) {
        g_timer_applied = true;
        ULONG after = timerResolution();
        LOG("ossched: timeBeginPeriod(1) applied (system %lu.%04lu -> %lu.%04lu ms)%s", before / 10000,
            before % 10000, after / 10000, after % 10000, g_vf ? " (os_timer=2: also with VanillaFixes)" : "");
    } else {
        LOG("ossched: timeBeginPeriod(1) failed");
    }
}

void applyWorkingSet() {
    if (g_key_wsmin <= 0) {
        LOG("ossched: os_wsmin_mb=0: no working-set floor");
        return;
    }
    SIZE_T curMin = 0, curMax = 0;
    DWORD flags = 0;
    GetProcessWorkingSetSizeEx(GetCurrentProcess(), &curMin, &curMax, &flags);
    WsLimits w = wsLimits(g_key_wsmin, curMax);
    // Both limits soft: Windows may still trim below the floor under memory pressure.
    if (SetProcessWorkingSetSizeEx(GetCurrentProcess(), w.min, w.max,
                                   QUOTA_LIMITS_HARDWS_MIN_DISABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE))
        LOG("ossched: working-set floor %u MB (was min %u KB, max %u KB; now max %u MB, soft limits)",
            (unsigned)(w.min >> 20), (unsigned)(curMin >> 10), (unsigned)(curMax >> 10), (unsigned)(w.max >> 20));
    else
        LOG("ossched: working-set floor %d MB: SetProcessWorkingSetSizeEx failed (%lu)", g_key_wsmin, GetLastError());
}

// --- Thread settings (main thread) -----------------------------------------------------------

bool isFirstThread(DWORD tid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    DWORD pid = GetCurrentProcessId(), oldest = 0;
    ULONGLONG oldestTime = ~0ull;
    THREADENTRY32 te;
    te.dwSize = sizeof te;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid) continue;
        HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
        if (!h) continue;
        FILETIME c, e, k, u;
        if (GetThreadTimes(h, &c, &e, &k, &u)) {
            ULONGLONG t = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
            if (t < oldestTime) oldestTime = t, oldest = te.th32ThreadID;
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    return oldest == tid;
}

void applyPerfCores() {
    if (!g_key_pcores) {
        LOG("ossched: os_pcores=0: main thread placement left to Windows");
        return;
    }
    if (!g_topo.hybrid()) {
        LOG("ossched: os_pcores: not a hybrid CPU, nothing to do");
        return;
    }
    auto getThread = k32<GetCpuSetsFn>("GetThreadSelectedCpuSets");
    auto getProcess = k32<GetCpuSetsFn>("GetProcessDefaultCpuSets");
    auto set = k32<SetThreadSelectedCpuSetsFn>("SetThreadSelectedCpuSets");
    // With no buffer these return the count in n (FALSE + ERROR_INSUFFICIENT_BUFFER when there are some).
    ULONG n = 0;
    if (getThread) getThread(GetCurrentThread(), nullptr, 0, &n);
    if (n) {
        LOG("ossched: os_pcores: the main thread already has %lu CPU sets (another tool); left alone", n);
        return;
    }
    if (getProcess) getProcess(GetCurrentProcess(), nullptr, 0, &n);
    if (n) {
        LOG("ossched: os_pcores: the process has %lu default CPU sets (Process Lasso...?); left alone", n);
        return;
    }
    DWORD_PTR pm = 0, sm = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm);
    ULONG ids[MAX_SETS];
    int k = pickPerfCores(g_sets, g_nsets, (uint32_t)pm, (uint32_t *)ids, MAX_SETS);
    if (!k) {
        LOG("ossched: os_pcores: no performance core in the process affinity (mask %08lx); left alone",
            (unsigned long)pm);
        return;
    }
    if (!set || !set(GetCurrentThread(), ids, (ULONG)k)) {
        LOG("ossched: os_pcores: SetThreadSelectedCpuSets failed (%lu)", set ? GetLastError() : 0ul);
        return;
    }
    n = 0;
    if (getThread) getThread(GetCurrentThread(), nullptr, 0, &n);
    LOG("ossched: main thread %lu on the %d P-core threads of class %d (CPU sets %lu-%lu; %lu selected)",
        GetCurrentThreadId(), k, g_topo.top, ids[0], ids[k - 1], n);
}

void applyThreadThrottling() {
    if (!g_key_nothrottle) return; // logged with the process part
    auto set = k32<SetThreadInformationFn>("SetThreadInformation");
    PowerThrottlingState s = {1, PT_EXECUTION_SPEED, 0};
    if (set && set(GetCurrentThread(), THREAD_POWER_THROTTLING, &s, sizeof s))
        LOG("ossched: main thread %lu: power throttling (EcoQoS) off", GetCurrentThreadId());
    else
        LOG("ossched: main thread power throttling: SetThreadInformation failed (%lu)", set ? GetLastError() : 0ul);
}

void applyMmcss() {
    if (!g_key_mmcss) {
        LOG("ossched: os_mmcss=0: no MMCSS");
        return;
    }
    HMODULE avrt = LoadLibraryA("avrt.dll");
    auto av = avrt ? (AvSetFn)(void *)GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW") : nullptr;
    DWORD task = 0;
    g_mmcss = av ? av(L"Games", &task) : nullptr;
    if (g_mmcss)
        LOG("ossched: main thread %lu: MMCSS \"Games\" (task index %lu, priority %d)", GetCurrentThreadId(), task,
            GetThreadPriority(GetCurrentThread()));
    else
        LOG("ossched: MMCSS \"Games\" failed (%lu)", av ? GetLastError() : 0ul);
}

void applyThreadSettings(const char *when) {
    LOG("ossched: thread settings on main thread %lu (%s)", GetCurrentThreadId(), when);
    applyPerfCores();
    applyThreadThrottling();
    g_thread_tid = GetCurrentThreadId();
}

// First frame, after VanillaFixes' calls: makes sure both process bits are
// controlled and off (VanillaFixes' second call drops its timer bit).
void fixProcessThrottling() {
    if (!g_key_nothrottle) return;
    auto get = k32<SetProcessInformationFn>("GetProcessInformation"); // same signature
    auto set = k32<SetProcessInformationFn>("SetProcessInformation");
    PowerThrottlingState s = {1, 0, 0};
    bool queried = get && get(GetCurrentProcess(), PROCESS_POWER_THROTTLING, &s, sizeof s);
    ThrottleFix f = throttleFix(g_key_nothrottle, queried, s.ControlMask, s.StateMask);
    if (!f.need) {
        LOG("ossched: process power throttling already off (control %lx state %lx)", s.ControlMask, s.StateMask);
        return;
    }
    PowerThrottlingState n = {1, f.control, f.state};
    if (set && set(GetCurrentProcess(), PROCESS_POWER_THROTTLING, &n, sizeof n))
        LOG("ossched: process power throttling: control %lx state %lx -> control %lx state %lx%s%s",
            queried ? s.ControlMask : 0ul, queried ? s.StateMask : 0ul, (unsigned long)f.control,
            (unsigned long)f.state, (f.added & PT_IGNORE_TIMER_RESOLUTION) ? " (IGNORE_TIMER_RESOLUTION added)" : "",
            queried ? "" : " (state could not be read)");
    else
        LOG("ossched: process power throttling at the first frame: SetProcessInformation failed (%lu)",
            set ? GetLastError() : 0ul);
}

void logState() {
    // What Windows reports now, after VanillaFixes' timekeeper calls.
    ULONG cur = timerResolution();
    char thr[64] = "unknown";
    auto get = k32<SetProcessInformationFn>("GetProcessInformation"); // same signature
    PowerThrottlingState s = {1, 0, 0};
    if (get && get(GetCurrentProcess(), PROCESS_POWER_THROTTLING, &s, sizeof s))
        wsprintfA(thr, "control %lx state %lx", s.ControlMask, s.StateMask);
    ULONG n = 0;
    auto getThread = k32<GetCpuSetsFn>("GetThreadSelectedCpuSets");
    if (getThread) getThread(GetCurrentThread(), nullptr, 0, &n);
    LOG("ossched: first frame on thread %lu: timer %lu.%04lu ms, process power throttling %s, "
        "%lu CPU sets selected, priority %d, VanillaFixes %s",
        GetCurrentThreadId(), cur / 10000, cur % 10000, thr, n, GetThreadPriority(GetCurrentThread()),
        g_vf ? "loaded" : "not loaded");
}

} // namespace

void install() {
    g_key_pcores = config_int("os_pcores", 1);
    g_key_nothrottle = config_int("os_nothrottle", 1);
    g_key_timer = config_int("os_timer", 1);
    g_key_mmcss = config_int("os_mmcss", 0);
    g_key_wsmin = config_int("os_wsmin_mb", 0);
    g_vf = GetModuleHandleA("VfPatcher.dll") != nullptr;
    g_start_tid = GetCurrentThreadId();
    LOG("ossched: os_pcores=%d os_nothrottle=%d os_timer=%d os_mmcss=%d os_wsmin_mb=%d; VanillaFixes %s",
        g_key_pcores, g_key_nothrottle, g_key_timer, g_key_mmcss, g_key_wsmin, g_vf ? "loaded" : "not loaded");

    readTopology();
    applyProcessThrottling();
    applyTimer();
    applyWorkingSet();
    if (isFirstThread(g_start_tid))
        applyThreadSettings("DLL start");
    else
        LOG("ossched: DllMain thread %lu is not the first thread: thread settings at the first frame", g_start_tid);
    g_first_frame_done = false;
}

void onSceneEnd() {
    if (g_first_frame_done) return;
    g_first_frame_done = true;
    if (g_thread_tid != GetCurrentThreadId()) {
        if (g_thread_tid)
            LOG("ossched: the frame runs on thread %lu, not %lu: applying the thread settings again here",
                GetCurrentThreadId(), g_thread_tid);
        applyThreadSettings("first frame");
    }
    fixProcessThrottling();
    applyMmcss();
    logState();
}

void remove() {
    if (g_mmcss) {
        HMODULE avrt = GetModuleHandleA("avrt.dll");
        auto rv = avrt ? (AvRevertFn)(void *)GetProcAddress(avrt, "AvRevertMmThreadCharacteristics") : nullptr;
        if (rv) rv(g_mmcss);
        g_mmcss = nullptr;
    }
    if (g_timer_applied) {
        if (auto end = winmm("timeEndPeriod")) end(1);
        g_timer_applied = false;
    }
}

int keyPcores() { return g_key_pcores; }
int keyNothrottle() { return g_key_nothrottle; }
int keyTimer() { return g_key_timer; }
int keyMmcss() { return g_key_mmcss; }
int keyWsmin() { return g_key_wsmin; }

} // namespace ossched
