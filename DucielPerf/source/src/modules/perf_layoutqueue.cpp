// Layout queue: faster CLayoutFrame "queue for layout" (0x7681B0), same
// result (see uilayout_core.h and docs/ui-frame-cost-analysis.md).
//
//   0x7681B0  __thiscall(CLayoutFrame *), no return value
//
// The client walks its whole pending-layout list for every frame it queues;
// the fast search walks the frame's own dependents list instead. Installed at
// startup like the other perf parts (layoutqueue=0 in ducielperf.cfg: not
// installed), then switchable live. Its detour also feeds the uiLayoutQueue
// frame counter, so framestats does not hook 0x7681B0 itself while this part
// is installed: the counter measures the fixed function.
//
// Only one copy of the fix per process: see uilayout_guard.h (uilayoutfix.dll,
// the standalone test DLL, stays inactive when this part is active and the
// other way round).
//
// Lua:
//   DucielPerf_LayoutQueueVerify([on]) -> 1 or nil
//       verify mode: the client's search also runs on every call and any
//       difference is logged (the client's answer is kept); costs as much as
//       the client's code, off by default and not saved
//   DucielPerf_GetLayoutQueueStats([t]) -> t
//       installed, on, verify, calls, already, none, one, walk, fallback,
//       verified, mismatches
#include "../core/core.h"
#include "../core/lua.h"
#include "framestats.h"
#include "perf.h"
#include "uilayout_bytes.h"
#include "uilayout_core.h"
#include "uilayout_guard.h"

namespace perf {

Switch g_sw_layoutqueue;

namespace {

constexpr uintptr_t ADDR_QUEUE = 0x7681B0;
const uilayout::Globals k_g = {(const uint32_t *)0xCF0BEC, 0xCF0BF0};

uilayout::Stats g_stats;
volatile bool g_verify;
HANDLE g_mutex[2];

typedef void(__fastcall *QueueFn)(uint32_t self, int edx);
QueueFn o_queue;

void __fastcall queueDetour(uint32_t self, int edx) {
    int64_t t = fstats::begin(fstats::UI_LAYOUT_QUEUE);
    if (!g_sw_layoutqueue.on || !self) {
        o_queue(self, edx);
    } else {
        auto mismatch = [](uint32_t f, uint32_t ref, uint32_t fast, uint32_t n) {
            if (n <= 20)
                LOG("layoutqueue: MISMATCH: frame 0x%08X: client inserts before 0x%08X, fix before 0x%08X "
                    "(client's kept)",
                    f, ref, fast);
        };
        if (!uilayout::queueFast(k_g, self, g_verify, g_stats, mismatch)) o_queue(self, edx);
    }
    fstats::end(fstats::UI_LAYOUT_QUEUE, t);
}

void logStats(const char *why) {
    const uilayout::Stats &s = g_stats;
    LOG("layoutqueue: stats (%s): %u calls, %u already queued, %u no pending dependent, %u one, %u walk, "
        "%u fallback, %u verified, %u mismatches",
        why, s.calls, s.already, s.none, s.one, s.walk, s.fallback, s.verified, s.mismatches);
}

bool codeOk() {
    bool ok = true;
    for (const uilayout::Region &r : uilayout::k_regions) {
        const uint8_t *p = (const uint8_t *)(uintptr_t)r.addr;
        int at = uilayout::checkRegion(r, p);
        if (at >= 0) {
            LOG("layoutqueue: code at 0x%08X+0x%X is not the client's (%02X, expected %02X)", r.addr, at, p[at],
                r.code[at]);
            ok = false;
        }
    }
    return ok;
}

// Argument 1: number (0 = off) or boolean; nil = off; none = query.
bool luaFlag(lua_State L, bool cur) {
    if (lua::gettop(L) < 1) return cur;
    int t = lua::type(L, 1);
    if (t == lua::TNIL) return false;
    if (t == lua::TBOOLEAN) return lua::toboolean(L, 1);
    if (lua::isnumber(L, 1)) return lua::tonumber(L, 1) != 0;
    return cur;
}

int __fastcall luaVerify(lua_State L) {
    if (g_sw_layoutqueue.installed) {
        bool on = luaFlag(L, g_verify);
        if (on != g_verify) {
            g_verify = on;
            LOG("layoutqueue: verify %s", on ? "on" : "off");
            if (!on) logStats("verify off");
        }
    }
    if (g_verify) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

using lua::setField;

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    const uilayout::Stats &s = g_stats;
    setField(L, 1, "installed", g_sw_layoutqueue.installed ? 1 : 0);
    setField(L, 1, "on", g_sw_layoutqueue.active() ? 1 : 0);
    setField(L, 1, "verify", g_verify ? 1 : 0);
    setField(L, 1, "calls", s.calls);
    setField(L, 1, "already", s.already);
    setField(L, 1, "none", s.none);
    setField(L, 1, "one", s.one);
    setField(L, 1, "walk", s.walk);
    setField(L, 1, "fallback", s.fallback);
    setField(L, 1, "verified", s.verified);
    setField(L, 1, "mismatches", s.mismatches);
    return 1;
}

} // namespace

bool installLayoutQueue() {
    if (!config_int("layoutqueue", 1)) {
        LOG("perf: layoutqueue not installed (layoutqueue=0 in ducielperf.cfg)");
        return false;
    }
    switch (uilayout::claimForDucielperf(g_mutex)) {
    case uilayout::CLAIM_OK: break;
    case uilayout::CLAIM_UILAYOUTFIX: LOG("layoutqueue: uilayoutfix.dll already active, skipped"); return false;
    default: LOG("layoutqueue: mutex failed (%lu); going on", GetLastError()); break;
    }
    if (!codeOk() || !hook(ADDR_QUEUE, &queueDetour, &o_queue, "CLayoutFrame_QueueResize")) {
        LOG("layoutqueue: client code differs (other patch or client build): not installed");
        uilayout::closeMutex(g_mutex[0]);
        uilayout::closeMutex(g_mutex[1]);
        return false;
    }
    g_sw_layoutqueue.installed = g_sw_layoutqueue.on = true;
    fstats::g_queue_hooked = true;
    LOG("layoutqueue: installed (dependents-list search for 0x7681B0)");
    return true;
}

bool setLayoutQueue(bool on) {
    if (!g_sw_layoutqueue.installed) return !on;
    if (on != g_sw_layoutqueue.on) {
        g_sw_layoutqueue.on = on;
        LOG("layoutqueue: %s", on ? "on" : "off (client's search)");
        if (!on) logStats("switched off");
    }
    return true;
}

// Registered even when not installed, so the addon can show why (installed = 0).
void registerLayoutQueueLua() {
    lua::registerFunction("DucielPerf_LayoutQueueVerify", &luaVerify);
    lua::registerFunction("DucielPerf_GetLayoutQueueStats", &luaStats);
}

} // namespace perf
