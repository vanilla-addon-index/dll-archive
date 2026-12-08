// Another player's visible item change without the local inventory UI refresh (0.9.66,
// setting visibleitem_skipui, default 1 = on since 0.9.66; 0 = off; -1 = not installed). docs/appearance.md.
//
//   0x5E2810  field callback of PLAYER_VISIBLE_ITEM_* (registered at 0x5E2F3F for 14 of the 19
//             slots of type 4 = player), __fastcall(ECX = slot block field offset, EDX = size;
//             guidLo, guidHi, old value block, registration parameter), ret 0x10. It looks the
//             player up and calls CGPlayer_C 0x5DEE30 (attachments, character component slot,
//             sheath, ranged, an event), once per changed slot, inside the update message.
//   0x5DEE30  starts with three calls that take nothing about that player (ECX = 0 or left
//             over) and recompute the *local* player's inventory state from the active player
//             object (0x468550 -> 0x468460):
//               0x5DEE70  0x4FCA20  list at 0xBDE000.. rebuilt, then the active player's items
//               0x5DEE75  0x4F60C0  the same kind of pass, while [0xBDCFB8] is set
//               0x5DEE7A  0x4C7EE0  inventory alert states (durability)
//             For another player they give the same answer as before. Measured in the raid
//             replay: a gear set swap (8 slot callbacks) is 24.4 ms, 24.1 ms of it these calls.
//
// With the setting on, the three call sites go to stubs that skip the call while the callback
// runs for a player who is not the local player. The local player's own changes are untouched.
// Nothing about other players' models changes: attachments, textures and sheath run as before.
//
// Lua: DucielPerf_VisibleItemSkipUi([0|1]) -> on, callbacks for other players, calls skipped.
#include <windows.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "callsite_core.h"
#include "framestats.h"
#include "perf.h"

namespace perf {

Switch g_sw_visibleitem;

namespace {

constexpr uintptr_t VISIBLE_ITEM_CB = 0x5E2810;
const uint8_t k_prologue[] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x0C, 0x56, 0x68, 0x42, 0x0D, 0x00, 0x00};

typedef uint32_t(__fastcall *CallbackFn)(uint32_t field, uint32_t size, uint32_t lo, uint32_t hi, uint32_t old,
                                          uint32_t user);
CallbackFn o_cb;
typedef void(__fastcall *UiFn)(uint32_t ecx, uint32_t edx);

struct Site {
    uintptr_t site, target;
};
const Site k_sites[3] = {{0x5DEE70, 0x4FCA20}, {0x5DEE75, 0x4F60C0}, {0x5DEE7A, 0x4C7EE0}};

volatile bool g_other; // inside the callback for a player who is not the local player
uint32_t g_callbacks, g_skipped;

template <int I> void __fastcall uiStub(uint32_t ecx, uint32_t edx) {
    if (g_other && g_sw_visibleitem.on) {
        g_skipped++;
        fstats::add(fstats::AP_ITEM_UI_SKIPPED, 1);
        return;
    }
    ((UiFn)k_sites[I].target)(ecx, edx);
}
const uintptr_t k_stubs[3] = {(uintptr_t)&uiStub<0>, (uintptr_t)&uiStub<1>, (uintptr_t)&uiStub<2>};

uint32_t __fastcall callbackDetour(uint32_t field, uint32_t size, uint32_t lo, uint32_t hi, uint32_t old,
                                   uint32_t user) {
    if (!g_sw_visibleitem.on) return o_cb(field, size, lo, hi, old, user);
    const uint64_t guid = ((uint64_t)hi << 32) | lo;
    const uint64_t me = wow::unitGUID("player");
    const bool prev = g_other;
    g_other = me != 0 && guid != me;
    if (g_other) g_callbacks++;
    const uint32_t r = o_cb(field, size, lo, hi, old, user);
    g_other = prev;
    return r;
}

int __fastcall luaSkipUi(lua_State L) {
    if (lua::gettop(L) >= 1 && g_sw_visibleitem.installed) {
        g_sw_visibleitem.on = lua::argOn(L, 1);
        LOG("visibleitem_skipui: %s (DucielPerf_VisibleItemSkipUi)", g_sw_visibleitem.on ? "on" : "off");
    }
    lua::pushnumber(L, g_sw_visibleitem.on ? 1 : 0);
    lua::pushnumber(L, g_callbacks);
    lua::pushnumber(L, g_skipped);
    return 3;
}

} // namespace

void registerVisibleItemLua() {
    if (g_sw_visibleitem.installed) lua::registerFunction("DucielPerf_VisibleItemSkipUi", &luaSkipUi);
}

bool setVisibleItemSkipUi(bool on) {
    if (!g_sw_visibleitem.installed) return false;
    g_sw_visibleitem.on = on;
    LOG("visibleitem_skipui: %s", on ? "on" : "off");
    return true;
}

bool installVisibleItem() {
    const int v = config_int("visibleitem_skipui", 1);
    if (v < 0) {
        LOG("visibleitem_skipui: not installed (visibleitem_skipui=-1)");
        return false;
    }
    if (memcmp((const void *)VISIBLE_ITEM_CB, k_prologue, sizeof k_prologue) != 0) {
        LOG("visibleitem_skipui: 0x%08X has unexpected bytes (another DLL?), not installed", (unsigned)VISIBLE_ITEM_CB);
        return false;
    }
    for (const Site &s : k_sites) {
        if (callsite::check((uint8_t *)s.site, s.site, s.target, 0) != callsite::ORIGINAL) {
            LOG("visibleitem_skipui: call at 0x%08X is not the client's call 0x%08X (another DLL?), not installed",
                (unsigned)s.site, (unsigned)s.target);
            return false;
        }
    }
    if (!hook(VISIBLE_ITEM_CB, &callbackDetour, &o_cb, "VisibleItemCallback")) return false;
    for (int i = 0; i < 3; i++) {
        int32_t rel = (int32_t)(k_stubs[i] - (k_sites[i].site + 5));
        patch_bytes(k_sites[i].site + 1, &rel, 4);
    }
    g_sw_visibleitem.installed = true;
    g_sw_visibleitem.on = v > 0;
    LOG("visibleitem_skipui: installed, %s", v > 0 ? "on (other players' visible item changes skip the local "
                                                     "inventory UI refresh)"
                                                   : "off (visibleitem_skipui=0)");
    return true;
}

} // namespace perf
