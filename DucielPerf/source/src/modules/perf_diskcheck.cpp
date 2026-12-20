// Disk check counter and per-folder tally (0.9.44).
//
//   0x646D90  disk check  __fastcall(path, struct _stat *out) -> 0 exists, -1 missing
//             (callers: 0x646A04 and eight sites in 0x648180)
//
// Only loose files are checked here; at start-up some 22,000 existing files
// in one frame (docs/freeze-triage.md). The detour times each call for the
// frame counter diskCheck and counts it under its folder (diskcheck_core.h).
// At every login screen and new in-game Lua state Logs\ducielperf.log gets the
// totals since the last one and the folders with the most checks, then the
// tally starts over; Logs\ducielperf_info.log gets them as one line (1.2:
// it keeps every session, ducielperf.log only the last process's). Called from the main thread and the file loader thread:
// the tally is under a lock. The game's answer is never changed.
#include <windows.h>

#include <string.h>

#include "../core/core.h"
#include "diskcheck_core.h"
#include "framestats.h"
#include "../core/infolog.h"
#include "perf.h"
#include "../core/timing.h"

namespace perf {

namespace {

constexpr uintptr_t ADDR_DISK_CHECK = 0x646D90;
// push ebp; mov ebp,esp; sub esp,0x310; mov eax,[0xC53F14]
const uint8_t k_prologue[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x10, 0x03, 0x00, 0x00, 0xA1, 0x14, 0x3F, 0xC5, 0x00};
constexpr int TOP = 12; // folders logged
constexpr int INFO_TOP = 6; // folders in the info log line (1.2)

typedef int(__fastcall *DiskCheckFn)(const char *path, void *out);
DiskCheckFn o_diskCheck;

diskcheck::Tally g_tally;
SRWLOCK g_lock = SRWLOCK_INIT;
char g_base[MAX_PATH]; // game folder, lowercased, ending in '\'
double g_ms_per_tick;
bool g_installed;

int __fastcall diskCheckDetour(const char *path, void *out) {
    int64_t t = fstats::begin(fstats::DISK_CHECK);
    const int64_t a = timing::now();
    int r = o_diskCheck(path, out);
    const int64_t d = timing::now() - a;
    if (path) {
        char key[diskcheck::KEY_MAX];
        diskcheck::folderKey(path, g_base, key);
        AcquireSRWLockExclusive(&g_lock);
        g_tally.add(key, r == 0, d);
        ReleaseSRWLockExclusive(&g_lock);
    }
    fstats::end(fstats::DISK_CHECK, t);
    return r;
}

} // namespace

void diskCheckLog(const char *when) {
    if (!g_installed) return;
    char info[400] = ""; // 1.2: the same, one line, for ducielperf_info.log (written outside the lock)
    AcquireSRWLockExclusive(&g_lock);
    if (g_tally.calls) {
        const diskcheck::Entry *top[TOP];
        int n = g_tally.top(top, TOP);
        long skipped = walkSkipTake();
        LOG("perf: disk checks before %s: %u (%u found) in %.0f ms, %u folders%s; %ld folders skipped (walkskip)",
            when, g_tally.calls, g_tally.found, g_tally.ticks * g_ms_per_tick, g_tally.used,
            g_tally.other ? " (more not tallied)" : "", skipped);
        diskcheck::formatInfoLine(g_tally, when, skipped, g_ms_per_tick, INFO_TOP, info, sizeof info);
        for (int i = 0; i < n; i++)
            LOG("perf:   %6u (%u found) %6.0f ms  %s", top[i]->calls, top[i]->found, top[i]->ticks * g_ms_per_tick,
                top[i]->key);
        if (g_tally.other) LOG("perf:   %6u in folders not tallied", g_tally.other);
    }
    g_tally.clear();
    ReleaseSRWLockExclusive(&g_lock);
    if (info[0]) infolog::event("%s", info);
}

bool installDiskCheck() {
    if (memcmp((const void *)ADDR_DISK_CHECK, k_prologue, sizeof k_prologue) != 0) {
        LOG("perf: disk check 0x646D90 has unexpected bytes (another DLL?), not counted");
        return false;
    }
    g_tally.e = (diskcheck::Entry *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                              sizeof(diskcheck::Entry) * diskcheck::SLOTS);
    if (!g_tally.e) return false;
    DWORD n = GetModuleFileNameA(nullptr, g_base, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(g_base, '\\') : nullptr;
    if (slash) slash[1] = 0;
    else g_base[0] = 0;
    for (char *p = g_base; *p; p++) *p = diskcheck::lower(*p);
    g_ms_per_tick = 1000.0 / (double)timing::freq();
    g_installed = hook(ADDR_DISK_CHECK, &diskCheckDetour, &o_diskCheck, "DiskCheck");
    return g_installed;
}

} // namespace perf
