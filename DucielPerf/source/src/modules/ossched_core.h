// OS scheduling settings (docs/wow-1.12-performance-horizons.md §4.8): pure
// logic, no Windows calls, so it can be tested on fake data
// (tests/test_ossched.cpp). The Windows side is in ossched.cpp.
//
// What VanillaFixes already does (VfPatcher.dll, read from its source and
// imports, so ossched does not do it twice):
//   - process timer resolution 0.5 ms (NtSetTimerResolution(5000), fallback
//     timeBeginPeriod(1)), never released;
//   - process power throttling off: SetProcessInformation(ProcessPowerThrottling),
//     one call for IGNORE_TIMER_RESOLUTION then one for EXECUTION_SPEED, StateMask 0
//     (the second replaces the first: only EXECUTION_SPEED stays, see below);
//   - SetThreadAffinityMask only on its own TSC calibration thread (the
//     game's timekeeper thread), never on the main thread;
//   - no CPU sets, no thread power throttling, no MMCSS, no working set.
// Both its calls run on the game's timekeeper thread, possibly after
// ducielperf's DllMain, so they are detected by VfPatcher.dll being loaded,
// not by querying the state at start.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace ossched {

// --- CPU topology (GetSystemCpuSetInformation) --------------------------------------------

// One SYSTEM_CPU_SET_INFORMATION entry, read from the raw buffer by offset
// (the layout is fixed by the Windows ABI; entries are walked by their Size).
struct CpuSet {
    uint32_t id;
    uint16_t group;
    uint8_t lp;   // logical processor index in its group
    uint8_t core; // core index (SMT siblings share it)
    uint8_t eff;  // efficiency class: higher = faster core (P-cores on hybrid CPUs)
    uint8_t flags;
};
constexpr uint8_t FLAG_PARKED = 1, FLAG_ALLOCATED = 2, FLAG_ALLOCATED_TO_TARGET = 4, FLAG_REALTIME = 8;

// Offsets in SYSTEM_CPU_SET_INFORMATION: Size 0, Type 4, Id 8, Group 12,
// LogicalProcessorIndex 14, CoreIndex 15, LastLevelCacheIndex 16,
// NumaNodeIndex 17, EfficiencyClass 18, AllFlags 19 (32 bytes in all).
constexpr size_t ENTRY_MIN = 20;

// Parses the buffer; returns the number of CPU set entries written to out
// (at most cap). Entries of other types or too short are skipped.
inline int parseCpuSets(const uint8_t *buf, size_t len, CpuSet *out, int cap) {
    int n = 0;
    size_t pos = 0;
    while (pos + 8 <= len && n < cap) {
        uint32_t size, type;
        memcpy(&size, buf + pos, 4);
        memcpy(&type, buf + pos + 4, 4);
        if (size < 8 || pos + size > len) break;
        if (type == 0 /* CpuSetInformation */ && size >= ENTRY_MIN) {
            const uint8_t *e = buf + pos;
            CpuSet c;
            memcpy(&c.id, e + 8, 4);
            memcpy(&c.group, e + 12, 2);
            c.lp = e[14];
            c.core = e[15];
            c.eff = e[18];
            c.flags = e[19];
            out[n++] = c;
        }
        pos += size;
    }
    return n;
}

constexpr int MAX_CLASSES = 4; // classes >= this are counted in the last slot

struct Topology {
    int logical = 0;
    int cores = 0;
    int classes = 0;   // distinct efficiency classes (2+ = hybrid)
    uint8_t top = 0;   // highest efficiency class (the performance cores)
    int logicalByClass[MAX_CLASSES] = {};
    int coresByClass[MAX_CLASSES] = {};
    bool hybrid() const { return classes > 1; }
};

inline Topology summarize(const CpuSet *s, int n) {
    Topology t;
    bool seen[256] = {};
    for (int i = 0; i < n; i++) {
        t.logical++;
        int c = s[i].eff < MAX_CLASSES ? s[i].eff : MAX_CLASSES - 1;
        t.logicalByClass[c]++;
        if (!seen[s[i].eff]) {
            seen[s[i].eff] = true;
            t.classes++;
        }
        if (s[i].eff > t.top) t.top = s[i].eff;
        bool first = true; // first logical processor of its (group, core)
        for (int j = 0; j < i && first; j++)
            if (s[j].group == s[i].group && s[j].core == s[i].core) first = false;
        if (first) {
            t.cores++;
            t.coresByClass[c]++;
        }
    }
    return t;
}

// CPU set ids of the performance cores the process may run on: the highest
// efficiency class, minus sets reserved for another process, minus logical
// processors outside the process affinity mask (group 0, first 32 only: a
// 32-bit process sees a 32-bit mask). Returns 0 when the CPU is not hybrid
// (then nothing is applied) or no P-core is usable.
inline int pickPerfCores(const CpuSet *s, int n, uint32_t processMask, uint32_t *out, int cap) {
    Topology t = summarize(s, n);
    if (!t.hybrid()) return 0;
    int k = 0;
    for (int i = 0; i < n && k < cap; i++) {
        if (s[i].eff != t.top) continue;
        if ((s[i].flags & FLAG_ALLOCATED) && !(s[i].flags & FLAG_ALLOCATED_TO_TARGET)) continue;
        if (s[i].group == 0 && s[i].lp < 32 && !(processMask & (1u << s[i].lp))) continue;
        out[k++] = s[i].id;
    }
    return k;
}

// --- Decisions per setting -------------------------------------------------------------

// os_timer: 0 off, 1 auto (skipped when VanillaFixes is loaded: it already
// asks for 0.5 ms, finer than timeBeginPeriod(1)), 2 always.
enum TimerAction { TIMER_OFF, TIMER_SKIP_VF, TIMER_APPLY };
inline TimerAction timerAction(int key, bool vfLoaded) {
    if (key <= 0) return TIMER_OFF;
    if (key == 1 && vfLoaded) return TIMER_SKIP_VF;
    return TIMER_APPLY;
}

// os_nothrottle, process part: the PROCESS_POWER_THROTTLING_* bits to switch
// off at DLL start. With VanillaFixes nothing is set then: its own calls run
// later (game's timekeeper thread) and each SetProcessInformation call
// replaces the whole state, so anything set at start would be overwritten.
// It means to switch off EXECUTION_SPEED (0x1) and IGNORE_TIMER_RESOLUTION
// (0x4) with one call per flag, and the second call replaces the first:
// measured in game, Windows reports control 1 after it, so the timer flag
// is lost. The first frame completes the state (throttleFix below). The
// thread part (THREAD_POWER_THROTTLING_EXECUTION_SPEED) is not done by
// VanillaFixes and is always applied when the key is on.
constexpr uint32_t PT_EXECUTION_SPEED = 0x1, PT_IGNORE_TIMER_RESOLUTION = 0x4;
constexpr uint32_t PT_WANTED = PT_EXECUTION_SPEED | PT_IGNORE_TIMER_RESOLUTION;
inline uint32_t processThrottleBits(int key, bool vfLoaded) {
    if (key <= 0 || vfLoaded) return 0;
    return PT_WANTED;
}

// First frame: the state to set so both wanted bits are controlled and off,
// keeping any other bits as they are. need = false when nothing is missing.
// When the state could not be read (queried = false), both bits are set.
struct ThrottleFix {
    bool need;
    uint32_t control, state, added;
};
inline ThrottleFix throttleFix(int key, bool queried, uint32_t control, uint32_t state) {
    if (key <= 0) return {false, control, state, 0};
    if (!queried) control = state = 0;
    uint32_t added = PT_WANTED & ~control;
    bool on = (state & PT_WANTED) != 0; // a wanted bit controlled but throttled
    if (!added && !on) return {false, control, state, 0};
    return {true, control | PT_WANTED, state & ~PT_WANTED, added};
}

// os_wsmin_mb: working-set floor in MB (0 = off). Returns the {min, max}
// bytes to pass to SetProcessWorkingSetSizeEx (both limits soft): the max is
// raised when it is below the new floor (the call needs min <= max).
constexpr int WSMIN_MAX_MB = 2048;
struct WsLimits {
    size_t min, max;
};
inline WsLimits wsLimits(int mb, size_t curMax) {
    if (mb > WSMIN_MAX_MB) mb = WSMIN_MAX_MB;
    size_t min = (size_t)mb << 20;
    size_t max = curMax;
    if (max < min + (64u << 20)) max = min + (64u << 20);
    return {min, max};
}

} // namespace ossched
