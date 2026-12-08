// Loose-file walk without non-game folders (0.9.47, setting walkskip).
// Which folders and why: walkskip_core.h.
//
//   0x646910  folder walk  __fastcall(base, rel, dir handle), ret 4; recursive
//             (0x646A58), roots from 0x646EA0 (base 0xC52418, the game
//             folder, or "." 0x8003D4 when it cannot be opened; then two
//             other roots). The caller opens and closes the handle, so a
//             skipped folder is just a return.
//
// Counts skipped folders; Logs\ducielperf.log gets them with the disk
// check tally (perf_diskcheck.cpp) at each login screen and UI load.
#include <windows.h>

#include <string.h>

#include "../core/core.h"
#include "perf.h"
#include "walkskip_core.h"

namespace perf {

Switch g_sw_walkskip;

namespace {

constexpr uintptr_t ADDR_WALK = 0x646910;
const uint8_t k_prologue[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x34, 0x01, 0x00, 0x00, 0x53, 0x56, 0x57};
const char *const GAME_ROOT = (const char *)0xC52418;
const char *const DOT_ROOT = (const char *)0x8003D4;

typedef void(__fastcall *WalkFn)(const char *base, const char *rel, void *dir);
WalkFn o_walk;
volatile LONG g_skipped;

void __fastcall walkDetour(const char *base, const char *rel, void *dir) {
    if (g_sw_walkskip.on && walkskip::skipFolder(rel, base == GAME_ROOT || base == DOT_ROOT)) {
        InterlockedIncrement(&g_skipped);
        return;
    }
    o_walk(base, rel, dir);
}

} // namespace

long walkSkipTake() { return InterlockedExchange(&g_skipped, 0); }

bool installWalkSkip() {
    if (!config_int("walkskip", 1)) {
        LOG("perf: folder walk skip off (walkskip=0 in ducielperf.cfg)");
        return false;
    }
    if (memcmp((const void *)ADDR_WALK, k_prologue, sizeof k_prologue) != 0) {
        LOG("perf: folder walk 0x646910 has unexpected bytes (another DLL?), not hooked");
        return false;
    }
    g_sw_walkskip.installed = g_sw_walkskip.on = hook(ADDR_WALK, &walkDetour, &o_walk, "FolderWalk");
    return g_sw_walkskip.installed;
}

} // namespace perf
