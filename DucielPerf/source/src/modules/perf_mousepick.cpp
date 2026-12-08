// World mouse pick reuse (0.9.65, setting mousepick_ms, default 50; 0 = off). Rule and
// reasons: mousepick_core.h; measurements: docs/bench-spikes.md.
//
//   0x481190  CGWorldFrame pick under the cursor __thiscall(frame, x, y, out), ret 0xC:
//             1 = ground / no object, 2 = an object (GUID first in out; the frame
//             keeps it at +0x348 as the mouseover). Two callers:
//   0x48184A  CGWorldFrame::OnLayerUpdate, every frame with the cursor over the world:
//             redirected here (call rel32), the only one reused;
//   0x481F47  0x481F00, a pick stored at frame +0x358: left alone (always picks).
//
// Lua: DucielPerf_MousePick([ms]) -> ms (0 = off), picks done, picks reused (since startup).
#include <windows.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "../core/timing.h"
#include "callsite_core.h"
#include "framestats.h"
#include "mousepick_core.h"
#include "perf.h"

namespace perf {

Switch g_sw_mousepick;

namespace {

constexpr uintptr_t SITE = 0x48184A;
constexpr uintptr_t PICK = 0x481190;

typedef uint32_t(__fastcall *PickFn)(uint32_t frame, int edx, uint32_t x, uint32_t y, uint32_t out);
PickFn o_pick = (PickFn)PICK;
int g_ms;
uint32_t g_picked, g_reused;
mousepick::Cache g_cache;

bool buttonDown() {
    return ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & 0x8000) != 0;
}

uint32_t __fastcall pickDetour(uint32_t frame, int edx, uint32_t x, uint32_t y, uint32_t out) {
    if (g_ms <= 0 || !out) {
        g_cache.have = false;
        return o_pick(frame, edx, x, y, out);
    }
    const int64_t now = timing::now() * 1000 / timing::freq();
    // 1.0: the buttons and the object are read only when the cache could answer (same
    // cursor, young pick); otherwise reuse() is false whatever they are.
    if (mousepick::candidate(g_cache, frame, x, y, now, g_ms) && !buttonDown() &&
        mousepick::reuse(g_cache, frame, x, y, now, g_ms, false, [] {
            const uint64_t g = mousepick::resultGuid(g_cache);
            return !g || wow::getObjectByGUID(g) != 0;
        }())) {
        memcpy((void *)(uintptr_t)out, g_cache.out, mousepick::OUT_BYTES);
        g_reused++;
        fstats::add(fstats::WF_PICK, 0, 1); // wfPick bytes = picks answered again
        return g_cache.result;
    }
    uint32_t r = o_pick(frame, edx, x, y, out);
    mousepick::store(g_cache, frame, x, y, now, r, (const uint8_t *)(uintptr_t)out);
    g_picked++;
    return r;
}

int __fastcall luaMousePick(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::isnumber(L, 1) && g_sw_mousepick.installed) {
        int ms = (int)lua::tonumber(L, 1);
        g_ms = ms < 0 ? 0 : ms > 500 ? 500 : ms;
        g_sw_mousepick.on = g_ms > 0;
        g_cache.have = false;
        LOG("mousepick: %d ms (DucielPerf_MousePick)", g_ms);
    }
    lua::pushnumber(L, g_ms);
    lua::pushnumber(L, g_picked);
    lua::pushnumber(L, g_reused);
    return 3;
}

} // namespace

void registerMousePickLua() {
    if (g_sw_mousepick.installed) lua::registerFunction("DucielPerf_MousePick", &luaMousePick);
}

bool installMousePick() {
    int ms = config_int("mousepick_ms", 50);
    if (ms < 0) {
        LOG("perf: mouse pick reuse not installed (mousepick_ms=-1)");
        return false;
    }
    uint8_t *code = (uint8_t *)SITE;
    if (callsite::check(code, SITE, PICK, (uintptr_t)&pickDetour) != callsite::ORIGINAL) {
        LOG("mousepick: call at 0x%08X is not the client's call 0x%08X (another DLL?), not installed", (unsigned)SITE,
            (unsigned)PICK);
        return false;
    }
    int32_t rel = (int32_t)((uintptr_t)&pickDetour - (SITE + 5));
    patch_bytes(SITE + 1, &rel, 4);
    g_ms = ms > 500 ? 500 : ms;
    g_sw_mousepick.installed = true;
    g_sw_mousepick.on = g_ms > 0;
    LOG("mousepick: installed, %s", g_ms ? "on" : "off (mousepick_ms=0)");
    if (g_ms) LOG("mousepick: the world pick under a still cursor is reused for up to %d ms", g_ms);
    return true;
}

} // namespace perf
