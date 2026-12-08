// Loading screen redraw throttle (0.9.52, setting loadbar). Why: loadbar_core.h.
//
//   0x407FD0  loading progress  __fastcall(ctx, edx, float fraction), ret 4:
//             stores the fraction and redraws the loading screen when it
//             changed. Set as the TOC loader's per-file callback by
//             0x48FFD4 (FrameXML and addons) and cleared after them.
//
// A skipped call leaves the client's stored fraction alone, so the next call
// that is let through sees a change and redraws with the latest value.
#include <windows.h>

#include <string.h>

#include "../core/core.h"
#include "loadbar_core.h"
#include "perf.h"
#include "../core/timing.h"

namespace perf {

Switch g_sw_loadbar;

namespace {

constexpr uintptr_t ADDR_PROGRESS = 0x407FD0;
// push ebp; mov ebp,esp; fld dword [ebp+8]; fcomp dword [0x882894]
const uint8_t k_prologue[] = {0x55, 0x8B, 0xEC, 0xD9, 0x45, 0x08, 0xD8, 0x1D, 0x94, 0x28, 0x88, 0x00};
constexpr int INTERVAL_MS = 50;

typedef void(__fastcall *ProgressFn)(uint32_t ctx, uint32_t edx, float fraction);
ProgressFn o_progress;
int64_t g_last, g_interval;
volatile LONG g_drawn, g_skipped;

void __fastcall progressDetour(uint32_t ctx, uint32_t edx, float fraction) {
    if (!g_sw_loadbar.on) {
        o_progress(ctx, edx, fraction);
        return;
    }
    if (!loadbar::shouldDraw(fraction, timing::now(), g_last, g_interval)) {
        InterlockedIncrement(&g_skipped);
        return;
    }
    o_progress(ctx, edx, fraction);
    g_last = fraction >= 1.0f ? 0 : timing::now(); // the next load starts with a redraw
    InterlockedIncrement(&g_drawn);
}

} // namespace

void loadBarTake(long *drawn, long *skipped) {
    *drawn = InterlockedExchange(&g_drawn, 0);
    *skipped = InterlockedExchange(&g_skipped, 0);
    g_last = 0;
}

bool installLoadBar() {
    if (!config_int("loadbar", 1)) {
        LOG("perf: loading screen redraw throttle off (loadbar=0 in ducielperf.cfg)");
        return false;
    }
    if (memcmp((const void *)ADDR_PROGRESS, k_prologue, sizeof k_prologue) != 0) {
        LOG("perf: loading progress 0x407FD0 has unexpected bytes (another DLL?), not hooked");
        return false;
    }
    g_interval = timing::freq() * INTERVAL_MS / 1000;
    g_sw_loadbar.installed = g_sw_loadbar.on = hook(ADDR_PROGRESS, &progressDetour, &o_progress, "LoadingProgress");
    return g_sw_loadbar.installed;
}

} // namespace perf
