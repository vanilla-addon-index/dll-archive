// Roster event coalescing (0.9.22, setting rostercoalesce, default off):
// PARTY_MEMBERS_CHANGED, RAID_ROSTER_UPDATE, PARTY_LEADER_CHANGED and
// PARTY_LOOT_METHOD_CHANGED are dispatched at most once per frame as they
// come, plus once at the end of the frame when more arrived. The rule is in
// rostercoalesce_core.h; why in docs/roster-coalesce.md.
//
//   0x703E50  FrameScript_SignalEvent, no arguments: __fastcall(ecx = event id).
//             Every argument-less event goes through it (251 calls in the
//             client); events with arguments use 0x703F50 and are not touched.
//
// The detour is created when the setting is first switched on, from the
// second rendered frame on (every other DLL has placed its own detours by
// then; MinHook chains through a jump already there). Switching off makes it
// call the client's code directly. The end-of-frame dispatches run from the
// SceneEnd hook (scripts.cpp) through 0x703E50 itself, so any other DLL's
// detour of it still sees them.
//
// Lua:
//   DucielPerf_GetRosterCoalesceStats([t]) -> t
//       installed, on, passed (first-in-frame dispatches), dropped,
//       trailing (end-of-frame dispatches)
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "framestats.h"
#include "perf.h"
#include "rostercoalesce_core.h"
#include "../core/timing.h"

namespace perf {

Switch g_sw_rostercoalesce;

namespace {

constexpr uintptr_t ADDR_SIGNAL = 0x703E50;
// mov edx,[0xCEEF68] / shl ecx,4: the client's first two instructions.
const uint8_t k_code[] = {0x8B, 0x15, 0x68, 0xEF, 0xCE, 0x00, 0xC1, 0xE1, 0x04};

typedef uint32_t(__fastcall *SignalFn)(uint32_t id);
SignalFn o_signal;

rostercoalesce::State g_state;
DWORD g_tid;           // main thread (first SceneEnd)
uint32_t g_frames;     // SceneEnds seen, capped
bool g_want;           // switched on, detour not created yet (waiting for frame 2)
bool g_failed;         // creating the detour failed: stays off

uint32_t __fastcall signalDetour(uint32_t id) {
    if (g_sw_rostercoalesce.on && timing::threadId() == g_tid &&
        !rostercoalesce::onSignal(g_state, id, GetTickCount())) {
        fstats::add(fstats::ROSTER_COALESCED, 1);
        return 0;
    }
    // 1.0: the event being dispatched, for /dperf events (perf_eventcoalesce.cpp):
    // 0x703E50's loop keeps no event id where its per-frame call (0x703EFB) could read it.
    if (g_eventStatsOn) eventStatsSignal(id);
    const uint32_t prev = g_signal0Id;
    g_signal0Id = id;
    const uint32_t r = o_signal(id);
    g_signal0Id = prev;
    return r;
}

bool createDetour() {
    const uint8_t *p = (const uint8_t *)ADDR_SIGNAL;
    bool client = memcmp(p, k_code, sizeof k_code) == 0;
    if (!client && p[0] != 0xE9) {
        LOG("rostercoalesce: 0x703E50 is neither the client's code nor a jump (%02X %02X %02X %02X %02X %02X); "
            "not installed",
            p[0], p[1], p[2], p[3], p[4], p[5]);
        return false;
    }
    if (!hook_set_enabled(ADDR_SIGNAL, (void *)&signalDetour, (void **)&o_signal, true,
                          "FrameScript_SignalEvent")) {
        LOG("rostercoalesce: detour of 0x703E50 failed; not installed");
        return false;
    }
    LOG("rostercoalesce: installed (0x703E50 %s)", client ? "client's code" : "already detoured by another DLL, chained");
    return true;
}

void applyWant() {
    if (!g_want || g_frames < 2) return;
    g_want = false;
    if (g_sw_rostercoalesce.installed) { // created earlier for /dperf events
        g_sw_rostercoalesce.on = true;
        return;
    }
    if (createDetour()) {
        g_sw_rostercoalesce.installed = true;
        g_sw_rostercoalesce.on = true;
    } else {
        g_failed = true;
    }
}

using lua::setField;

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    setField(L, 1, "installed", g_sw_rostercoalesce.installed ? 1 : 0);
    setField(L, 1, "on", g_sw_rostercoalesce.active() || g_want ? 1 : 0);
    setField(L, 1, "passed", g_state.passed);
    setField(L, 1, "dropped", g_state.dropped);
    setField(L, 1, "trailing", g_state.trailing);
    return 1;
}

} // namespace

uint32_t g_signal0Id = 0xFFFFFFFFu;

// 1.0 (/dperf events): the 0x703E50 detour without roster coalescing, so the
// argument-less events can be named. From the second rendered frame on, as for
// the setting. False when it cannot be created (yet).
bool rosterEnsureDetour() {
    if (g_sw_rostercoalesce.installed) return true;
    if (g_failed || g_frames < 2) return false;
    if (!createDetour()) {
        g_failed = true;
        return false;
    }
    g_sw_rostercoalesce.installed = true; // .on stays as set: coalescing only when switched on
    return true;
}

bool installRosterCoalesce() {
    g_want = config_int("rostercoalesce", 0) != 0;
    if (g_want) LOG("rostercoalesce: on (installed at the second rendered frame)");
    return g_want;
}

bool rosterCoalesceOn() { return g_sw_rostercoalesce.active() || g_want; }

bool setRosterCoalesce(bool on) {
    if (on) {
        if (g_failed) return false;
        if (g_sw_rostercoalesce.installed) {
            g_sw_rostercoalesce.on = true;
        } else {
            g_want = true;
            applyWant();
            if (g_failed) return false;
        }
    } else {
        g_want = false;
        g_sw_rostercoalesce.on = false;
    }
    LOG("rostercoalesce: %s", on ? "on" : "off");
    return true;
}

// SceneEnd, before the client's: dispatch what was held back this frame.
void rosterOnSceneEnd() {
    if (!g_tid) g_tid = timing::threadId();
    if (timing::threadId() != g_tid) return;
    if (g_frames < 2) g_frames++;
    applyWant();
    if (!g_sw_rostercoalesce.installed) return;
    int64_t t0 = fstats::begin();
    // Held-back events are sent even if the setting was just switched off.
    int n = rostercoalesce::flush(g_state, GetTickCount(),
                                  [](uint32_t id) { ((SignalFn)ADDR_SIGNAL)(id); });
    if (n) fstats::add(fstats::ROSTER_COALESCED, 0, n, t0);
}

void registerRosterCoalesceLua() { lua::registerFunction("DucielPerf_GetRosterCoalesceStats", &luaStats); }

} // namespace perf
