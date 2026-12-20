// Spell areas told to addons as they come and go (1.3), instead of polling DP_ScanAreaEffects:
//
//   DP_SetAreaCallback(func [, filter]) -> 1 | nil, reason
//       func("add", guid, spellId, caster, radius, x, y, z, facing)
//       func("remove", guid, spellId)
//       filter: a table whose keys are spell ids (as DP_ScanAreaEffects), copied. One
//       subscription per function: the same one again changes its filter. The areas already
//       there are told too, at the next delivery: never from inside this call.
//   DP_RemoveAreaCallback(func) -> 1 | nil
//
// Two detours and a call note that something changed, and nothing else (no Lua from a packet):
//   0x5D5420  CGDynamicObject_C's init (create block of the update packet, call at 0x465E37)
//   0x465D8E  the same block for an object the client still has, refreshed without its init: an
//             area back in range while something still referenced it (seen in the game)
//   0x464920  the object manager's destroy by GUID (destroy packet, out of range block, a
//             referenced object let go): every object type
// The delivery is at the call of CSimpleTop's update (0x764340 -> 0x765650), once a frame: after
// the frame's packets, before the addons' OnUpdate and before the world is drawn, so a shape
// drawn from the callback shows in the same frame. From the main loop, outside any Lua call.
// It walks the objects only when something was noted, and once a second in case a way in or
// out was missed.
// Nothing is hooked until the first DP_SetAreaCallback. docs/area-callbacks.md
#include <stdio.h>
#include <string.h>

#include <vector>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "areacb_core.h"
#include "callsite_core.h"
#include "modules.h"
#include "prologue_core.h"

namespace areacb {
namespace {

constexpr uintptr_t FN_DYNOBJ_INIT = 0x5D5420; // __thiscall(object, 3 args), ret 0xC
constexpr uintptr_t FN_OBJ_DESTROY = 0x464920; // __stdcall(guid low, guid high)
constexpr uintptr_t SITE_UI_UPDATE = 0x764340; // call 0x765650, CSimpleTop's __thiscall(top, elapsed)
constexpr uintptr_t FN_UI_UPDATE = 0x765650;
constexpr uintptr_t SITE_REFRESH = 0x465D8E; // call 0x465330, __fastcall(packet, 1, guid low, high)
constexpr uintptr_t FN_REFRESH = 0x465330;
const uint8_t k_init[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x45, 0x10, 0x8B, 0x55, 0x08};
const uint8_t k_destroy[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x53, 0x8B, 0x5D, 0x08, 0x56, 0x57};

constexpr uint32_t TYPE_DYNAMICOBJECT = 6;
constexpr uintptr_t OBJ_NEXT = 0x3C;
constexpr uintptr_t OBJ_FLAGS = 0xE4; // 0x10: destroyed by the server, kept while something references it
constexpr uint32_t OBJ_FLAG_DESTROYED = 0x10;
constexpr uintptr_t DESC_CASTER = 0x06 * 4, DESC_SPELL = 0x09 * 4, DESC_RADIUS = 0x0A * 4, DESC_POS = 0x0B * 4;

// The taint of the code running and the depth of protected runs: as the client runs a
// frame's script (0x702710), with the taint the function was given with.
constexpr uintptr_t LUA_TAINT = 0xCEEAC0, LUA_TAINT_DEPTH = 0xCEEAC4;

constexpr uint32_t FULL_SCAN_MS = 1000;
constexpr const char *REGISTRY_KEY = "DucielPerf_AreaCallbacks"; // { [id] = func, [func] = id }

struct Callback {
    int id;
    uint32_t taint;
    uint32_t errors;
};

Tracker g_tracker;
std::vector<Callback> g_callbacks;
lua_State g_state; // the subscribers' one
bool g_hooked;     // tried; g_poll: a detour is missing, scan every frame instead
bool g_poll;
bool g_dirty;
uint32_t g_last_scan;
uint32_t g_calls, g_errors, g_scans; // this Lua state

uint32_t(__fastcall *o_init)(uint32_t, int, uint32_t, uint32_t, uint32_t);
uint32_t __fastcall initDetour(uint32_t obj, int edx, uint32_t a, uint32_t b, uint32_t c) {
    g_dirty = true;
    return o_init(obj, edx, a, b, c);
}

uint32_t(__stdcall *o_destroy)(uint32_t, uint32_t);
uint32_t __stdcall destroyDetour(uint32_t lo, uint32_t hi) {
    if (g_tracker.areas()) g_tracker.destroyed(((uint64_t)hi << 32) | lo);
    return o_destroy(lo, hi);
}

uintptr_t g_refresh; // what the call pointed to
uint32_t __fastcall refreshDetour(uint32_t packet, uint32_t edx, uint32_t lo, uint32_t hi) {
    g_dirty = true;
    return fn<uint32_t(__fastcall *)(uint32_t, uint32_t, uint32_t, uint32_t)>(g_refresh)(packet, edx, lo, hi);
}

void scan() {
    g_dirty = false;
    g_last_scan = GetTickCount();
    g_scans++;
    g_tracker.beginScan();
    const uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    for (uint32_t cur = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET); cur != 0 && (cur & 1) == 0;
         cur = rd<uint32_t>(cur + OBJ_NEXT)) {
        if (!wow::isValidPtr(cur) || rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET) != TYPE_DYNAMICOBJECT) continue;
        const uint32_t d = wow::getDescriptor(cur);
        if (!wow::isValidPtr(d) || (rd<uint32_t>(cur + OBJ_FLAGS) & OBJ_FLAG_DESTROYED)) continue;
        Area a = {};
        a.guid = rd<uint64_t>(cur + addr::OBJECT_GUID_OFFSET);
        a.caster = rd<uint64_t>(d + DESC_CASTER);
        a.spell = rd<uint32_t>(d + DESC_SPELL);
        a.radius = rd<float>(d + DESC_RADIUS);
        a.x = rd<float>(d + DESC_POS);
        a.y = rd<float>(d + DESC_POS + 4);
        a.z = rd<float>(d + DESC_POS + 8);
        a.facing = rd<float>(d + DESC_POS + 12);
        g_tracker.found(a);
    }
    g_tracker.endScan();
}

Callback *findCallback(int id) {
    for (Callback &c : g_callbacks)
        if (c.id == id) return &c;
    return nullptr;
}

void pushGuid(lua_State L, uint64_t guid) {
    char s[24];
    snprintf(s, sizeof s, "0x%016llX", (unsigned long long)guid);
    lua::pushstring(L, s);
}

// lua_pcall's error function, at a subscriber's first error: the game's error handler (the
// error window, or an addon's: it can still read the stack here), and the log.
int __fastcall onError(lua_State L) {
    const char *msg = lua::isstring(L, 1) ? lua::tostring(L, 1) : nullptr;
    LOG("area callbacks: error in an addon's function, told once (it stays subscribed): %s", msg ? msg : "(no text)");
    lua::getglobal(L, "geterrorhandler");
    if (lua::type(L, -1) == lua::TFUNCTION && lua::pcall(L, 0, 1, 0) == 0 && lua::type(L, -1) == lua::TFUNCTION) {
        lua::pushvalue(L, 1);
        lua::pcall(L, 1, 0, 0);
    }
    return 0;
}

// registry[REGISTRY_KEY], made if missing.
void pushTable(lua_State L) {
    lua::pushstring(L, REGISTRY_KEY);
    lua::gettable(L, lua::REGISTRYINDEX);
    if (lua::type(L, -1) == lua::TTABLE) return;
    lua::pop(L, 1);
    lua::newtable(L);
    lua::pushstring(L, REGISTRY_KEY);
    lua::pushvalue(L, -2);
    lua::settable(L, lua::REGISTRYINDEX);
}

// False: the Lua state is gone.
bool callAddon(const Event &e) {
    Callback *c = findCallback(e.sub);
    if (!c) return true;
    const lua_State L = g_state;
    const int top = lua::gettop(L);
    const bool report = c->errors == 0;
    if (report) lua::pushcfunction(L, &onError);
    pushTable(L);
    lua::pushnumber(L, e.sub);
    lua::gettable(L, -2);
    lua::remove(L, -2);
    const Area &a = e.area;
    lua::pushstring(L, e.add ? "add" : "remove");
    pushGuid(L, a.guid);
    lua::pushnumber(L, a.spell);
    int nargs = 3;
    if (e.add) {
        pushGuid(L, a.caster);
        const float v[] = {a.radius, a.x, a.y, a.z, a.facing};
        for (float f : v) lua::pushnumber(L, f);
        nargs += 6;
    }
    // Both put back as they were: an error can leave the depth of a run it cut short.
    const uint32_t taint = rd<uint32_t>(LUA_TAINT), depth = rd<uint32_t>(LUA_TAINT_DEPTH);
    wr<uint32_t>(LUA_TAINT_DEPTH, depth + 1);
    wr<uint32_t>(LUA_TAINT, c->taint);
    const int err = lua::pcall(L, nargs, 0, report ? top + 1 : 0);
    wr<uint32_t>(LUA_TAINT, taint);
    wr<uint32_t>(LUA_TAINT_DEPTH, depth);
    g_calls++;
    if (lua::getContext() != L || g_state != L) return false;
    lua::settop(L, top);
    if (err) {
        g_errors++;
        c = findCallback(e.sub); // it may have left, and the list moved
        if (c) c->errors++;
    }
    return true;
}

void reset() {
    if (g_calls) LOG("area callbacks: this UI session: %u calls, %u errors, %u scans", g_calls, g_errors, g_scans);
    g_calls = g_errors = g_scans = 0;
    g_tracker.reset();
    g_callbacks.clear();
    g_state = nullptr;
}

void tick() {
    const lua_State L = (lua_State)rd<uint32_t>(addr::LUA_STATE);
    if (L != g_state) {
        reset();
        return;
    }
    const bool in_game = wow::isInGame();
    if (!in_game || g_dirty || g_poll || GetTickCount() - g_last_scan >= FULL_SCAN_MS) {
        // The player only before a reading: looking it up by unit name costs 6 us (other DLLs hook it).
        if (in_game && wow::getLocalPlayer()) {
            scan();
        } else {
            g_tracker.worldLost();
            g_dirty = true;
        }
    }
    if (g_tracker.pending()) g_tracker.deliver(&callAddon);
}

uintptr_t g_ui_update; // what the call pointed to
uint32_t __fastcall uiUpdateDetour(uint32_t top, int edx, float elapsed) {
    if (g_tracker.anySubscriber()) tick();
    return fn<uint32_t(__fastcall *)(uint32_t, int, float)>(g_ui_update)(top, edx, elapsed);
}

// At the first subscription, then left in place. False: no delivery possible.
bool hookOnce() {
    if (g_hooked) return g_ui_update != 0;
    g_hooked = true;
    const callsite::Result r = callsite::set((uint8_t *)SITE_UI_UPDATE, SITE_UI_UPDATE, true, FN_UI_UPDATE,
                                             (uintptr_t)&uiUpdateDetour, &g_ui_update, write_code);
    if (r == callsite::NOT_A_CALL) {
        LOG("area callbacks: off, the UI update's call at 0x%08X is not the client's", (unsigned)SITE_UI_UPDATE);
        return false;
    }
    const bool known = prologue::checkClient(FN_DYNOBJ_INIT, k_init, sizeof k_init) != prologue::CHANGED &&
                       prologue::checkClient(FN_OBJ_DESTROY, k_destroy, sizeof k_destroy) != prologue::CHANGED;
    bool ok = known;
    if (known) {
        hooks_batch_begin();
        ok &= hook_set_enabled(FN_DYNOBJ_INIT, (void *)&initDetour, (void **)&o_init, true, "CGDynamicObject init");
        ok &= hook_set_enabled(FN_OBJ_DESTROY, (void *)&destroyDetour, (void **)&o_destroy, true, "ObjectMgr destroy");
        ok &= hooks_batch_end();
        ok &= callsite::set((uint8_t *)SITE_REFRESH, SITE_REFRESH, true, FN_REFRESH, (uintptr_t)&refreshDetour,
                            &g_refresh, write_code) != callsite::NOT_A_CALL;
    }
    g_poll = !ok;
    LOG("area callbacks: on (%s; UI update %s)",
        g_poll ? "client functions changed by something else: the objects are read every frame" : "hooked",
        callsite::resultText(r));
    return true;
}

// The id of the function at index 1, or 0. Leaves the callbacks' table on top.
int idOfArgument(lua_State L) {
    pushTable(L);
    lua::pushvalue(L, 1);
    lua::gettable(L, -2);
    const int id = lua::type(L, -1) == lua::TNUMBER ? (int)lua::tonumber(L, -1) : 0;
    lua::pop(L, 1);
    return findCallback(id) ? id : 0;
}

int __fastcall luaSetAreaCallback(lua_State L) {
    const int t = lua::type(L, 2);
    if (lua::type(L, 1) != lua::TFUNCTION || (t != lua::TTABLE && t != lua::TNIL && t != lua::TNONE)) {
        lua::error(L, "Usage: DP_SetAreaCallback(func [, filter]) -> 1; filter: a table whose keys are spell ids");
        return 0;
    }
    const uint32_t taint = rd<uint32_t>(LUA_TAINT);
    lua::settop(L, 2);
    if (!hookOnce()) {
        lua::pushnil(L);
        lua::pushstring(L, "unavailable");
        return 2;
    }
    std::vector<uint32_t> spells;
    if (t == lua::TTABLE) {
        lua::pushnil(L);
        while (lua::next(L, 2)) {
            lua::pop(L, 1); // the value; the key stays for lua_next
            if (lua::type(L, -1) == lua::TNUMBER) {
                const double id = lua::tonumber(L, -1);
                if (id >= 1 && id <= 0x7FFFFFFF) spells.push_back((uint32_t)id);
            }
        }
    }
    const std::vector<uint32_t> *filter = t == lua::TTABLE ? &spells : nullptr;
    int id = idOfArgument(L);
    if (id) {
        g_tracker.setFilter(id, filter);
    } else {
        id = g_tracker.subscribe(filter);
        g_callbacks.push_back(Callback{id, taint, 0});
        g_state = lua::getContext();
        g_dirty = true; // nothing was noted while nobody listened
        lua::pushnumber(L, id);
        lua::pushvalue(L, 1);
        lua::settable(L, -3); // t[id] = func
        lua::pushvalue(L, 1);
        lua::pushnumber(L, id);
        lua::settable(L, -3); // t[func] = id
    }
    lua::pushnumber(L, 1);
    return 1;
}

int __fastcall luaRemoveAreaCallback(lua_State L) {
    if (lua::type(L, 1) != lua::TFUNCTION) {
        lua::error(L, "Usage: DP_RemoveAreaCallback(func) -> 1, or nil if it was not subscribed");
        return 0;
    }
    lua::settop(L, 1);
    const int id = idOfArgument(L);
    if (!id) {
        lua::pushnil(L);
        return 1;
    }
    g_tracker.unsubscribe(id);
    for (size_t i = 0; i < g_callbacks.size(); i++)
        if (g_callbacks[i].id == id) {
            g_callbacks.erase(g_callbacks.begin() + (ptrdiff_t)i);
            break;
        }
    lua::pushnumber(L, id);
    lua::pushnil(L);
    lua::settable(L, -3);
    lua::pushvalue(L, 1);
    lua::pushnil(L);
    lua::settable(L, -3);
    lua::pushnumber(L, 1);
    return 1;
}

} // namespace

void onNewLuaState() { reset(); }

void onWorldCleanup() {
    g_tracker.worldLost();
    g_dirty = true;
}

void registerLua() {
    lua::registerFunction("DP_SetAreaCallback", &luaSetAreaCallback);
    lua::registerFunction("DP_RemoveAreaCallback", &luaRemoveAreaCallback);
}

} // namespace areacb
