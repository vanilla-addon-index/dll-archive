// Diagnostic (0.9.66, setting groupdiag, default 0; docs/appearance.md): where the
// PARTY_MEMBERS_CHANGED dispatch of the SMSG_GROUP_LIST handler goes.
//
//   0x5E6C66  handler 0x5E6A40: FrameScript_SignalEvent 0x703E50 (ecx = 0xDA,
//             PARTY_MEMBERS_CHANGED, no arguments). Redirected: marks the dispatch.
//   0x703EFB  0x703E50's loop over the event's registered frames: 0x702690
//             __thiscall(node, arg), ret 4: [arg] the handler reference, [arg+4] the frame's
//             name (char *, "" for an unnamed frame); then 0x704D50 runs the Lua handler
//             itself (not through the script runner 0x702710: scripttime does not see it).
//             Redirected: timed per registered frame while the mark is set.
//
// Each such dispatch writes one line to ducielperf.log: total, frames, and the slowest
// frames grouped by name (unnamed frames together).
// Investigation tool: compiled only in diag builds (./build.sh diag, DP_DIAG); the
// header gives empty stand-ins otherwise.
#ifdef DP_DIAG
#include <windows.h>

#include <string.h>

#include <algorithm>

#include "../core/core.h"
#include "../core/timing.h"
#include "callsite_core.h"
#include "perf.h"

namespace perf {

namespace {

constexpr uintptr_t SITE_SIGNAL = 0x5E6C66, SIGNAL = 0x703E50;
constexpr uintptr_t SITE_FRAME = 0x703EFB, FRAME_EVENT = 0x702690;

bool g_mark;
struct Hit {
    const char *name;
    int64_t ticks;
};
Hit g_hits[1024];
int g_n;

typedef uint32_t(__fastcall *SignalFn)(uint32_t id, uint32_t edx);
typedef uint32_t(__fastcall *FrameFn)(uint32_t node, uint32_t edx, uint32_t arg);

uint32_t __fastcall frameStub(uint32_t node, uint32_t edx, uint32_t arg) {
    if (!g_mark) return ((FrameFn)FRAME_EVENT)(node, edx, arg);
    const int64_t t0 = timing::now();
    const uint32_t r = ((FrameFn)FRAME_EVENT)(node, edx, arg);
    if (g_n < 1024) {
        Hit &h = g_hits[g_n++];
        // 0x702690 reads [arg] (the handler reference, an integer) and [arg + 4] (the frame
        // object, made the current `this`). Only the latter is a pointer.
        const uint32_t p = arg ? *(uint32_t *)(uintptr_t)(arg + 4) : 0;
        h.name = p >= 0x10000 ? (const char *)(uintptr_t)p : "";
        h.ticks = timing::now() - t0;
    }
    return r;
}

double msOf(int64_t t) { return (double)t * 1000.0 / (double)timing::freq(); }

uint32_t __fastcall signalStub(uint32_t id, uint32_t edx) {
    g_mark = true;
    g_n = 0;
    const int64_t t0 = timing::now();
    const uint32_t r = ((SignalFn)SIGNAL)(id, edx);
    const int64_t all = timing::now() - t0;
    g_mark = false;
    // By class: sum per vtable.
    struct Cls {
        const char *name;
        int64_t ticks;
        int n;
    } cls[64];
    int nc = 0;
    int64_t frames = 0;
    for (int i = 0; i < g_n; i++) {
        frames += g_hits[i].ticks;
        int j = 0;
        while (j < nc && strcmp(cls[j].name, g_hits[i].name) != 0) j++;
        if (j == nc) {
            if (nc == 64) continue;
            cls[nc++] = {g_hits[i].name, 0, 0};
        }
        cls[j].ticks += g_hits[i].ticks;
        cls[j].n++;
    }
    std::sort(cls, cls + nc, [](const Cls &a, const Cls &b) { return a.ticks > b.ticks; });
    char line[1024];
    int p = snprintf(line, sizeof line, "groupdiag: event 0x%X %.2f ms, %d frames %.2f ms; by name:", (unsigned)id,
                     msOf(all), g_n, msOf(frames));
    for (int j = 0; j < nc && j < 8 && p < (int)sizeof line - 80; j++)
        p += snprintf(line + p, sizeof line - p, " [%.40s] %.2f ms/%d", cls[j].name[0] ? cls[j].name : "(unnamed)",
                      msOf(cls[j].ticks), cls[j].n);
    LOG("%s", line);
    return r;
}

} // namespace

bool installGroupDiag() {
    if (config_int("groupdiag", 0) <= 0) return false;
    if (callsite::check((uint8_t *)SITE_SIGNAL, SITE_SIGNAL, SIGNAL, 0) != callsite::ORIGINAL ||
        callsite::check((uint8_t *)SITE_FRAME, SITE_FRAME, FRAME_EVENT, 0) != callsite::ORIGINAL) {
        LOG("groupdiag: call sites changed (another DLL?), not installed");
        return false;
    }
    int32_t rel = (int32_t)((uintptr_t)&signalStub - (SITE_SIGNAL + 5));
    patch_bytes(SITE_SIGNAL + 1, &rel, 4);
    rel = (int32_t)((uintptr_t)&frameStub - (SITE_FRAME + 5));
    patch_bytes(SITE_FRAME + 1, &rel, 4);
    LOG("groupdiag: installed (PARTY_MEMBERS_CHANGED of SMSG_GROUP_LIST timed per frame)");
    return true;
}

} // namespace perf

#endif // DP_DIAG
