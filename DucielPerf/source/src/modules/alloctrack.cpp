// Per-addon Lua allocation accounting (garbage rate per addon).
//
// Hook: LuaMemoryRealloc (0x6FC980), the wrapper every Lua allocation and
// free goes through (it maintains global_State.totalbytes):
//   __fastcall(L, block, [oldsize, newsize, ?, ?]) -> new block, ret 0x10
// Each growth (newsize > oldsize) is charged to the addon whose Lua code is
// running (see alloctrack_core.h). The hook is only installed while tracking
// is on, so it costs nothing when off (the default).
//
// Lua API:
//   DucielPerf_AllocTracking([on]) -> on      query, or switch on/off
//   GetAddOnAllocations("name") -> bytes, count   cumulative since on/reset
//   DucielPerf_GetAllocations([bytesT [, countT]]) -> numBuckets
//       fills bytesT[name] = bytes, countT[name] = count for every bucket;
//       pass the same tables every time to avoid creating garbage
//   DucielPerf_ResetAllocations()
// Bucket names: addon folder names, "FrameXML", "GlueXML", "(engine)"
// (no Lua function running) and "(unknown)" (unrecognized source).
#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "alloctrack_core.h"
#include "modules.h"

namespace alloctrack {
namespace {

constexpr uintptr_t ADDR_LUA_MEMORY_REALLOC = 0x6FC980;
constexpr uintptr_t ADDR_ADJUST_VARARGS = 0x6F6200;

State g_state;
bool g_on;
int g_unknown_logged;

void logUnknown(const char *src, uint32_t len) {
    if (g_unknown_logged >= 32) return;
    g_unknown_logged++;
    LOG("alloctrack: unrecognized source: %.*s", (int)(len > 120 ? 120 : len), src);
}

typedef void *(__fastcall *ReallocFn)(uint32_t L, void *block, uint32_t oldsize, uint32_t newsize, uint32_t a,
                                      uint32_t b);
ReallocFn o_realloc;

void *__fastcall reallocDetour(uint32_t L, void *block, uint32_t oldsize, uint32_t newsize, uint32_t a, uint32_t b) {
    account(g_state, L, oldsize, newsize);
    return o_realloc(L, block, oldsize, newsize, a, b);
}

// adjust_varargs: __fastcall(L, nfixargs, [base]), ret 4. Builds the `arg`
// table of a vararg Lua function from luaD_precall (0x6F60AB), while the
// caller's call record is still the current one.
typedef void(__fastcall *VarargFn)(uint32_t L, int nfix, uint32_t base);
VarargFn o_vararg;
bool g_vararg_ok; // prologue checked at install

void __fastcall varargDetour(uint32_t L, int nfix, uint32_t base) {
    VarargSaved prev = varargBegin(g_state, L, base);
    o_vararg(L, nfix, base);
    varargEnd(g_state, prev);
}

bool setTracking(bool on) {
    if (on == g_on) return true;
    if (!hook_set_enabled(ADDR_LUA_MEMORY_REALLOC, (void *)&reallocDetour, (void **)&o_realloc, on,
                          "LuaMemoryRealloc"))
        return false;
    // Optional: without it, `arg` tables are charged to the caller.
    if (g_vararg_ok &&
        !hook_set_enabled(ADDR_ADJUST_VARARGS, (void *)&varargDetour, (void **)&o_vararg, on, "adjust_varargs")) {
        LOG("alloctrack: vararg hook failed; arg tables charged to the caller");
        g_vararg_ok = false;
    }
    g_state.vararg_src = 0;
    if (on) reset(g_state);
    g_on = on;
    LOG("alloctrack: %s", on ? "on" : "off");
    return true;
}

// --- Lua API ------------------------------------------------------------------------

int __fastcall luaAllocTracking(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::type(L, 1) != lua::TNIL) {
        bool on = lua::argOn(L, 1);
        setTracking(on);
    }
    if (g_on) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

int __fastcall luaGetAddOnAllocations(lua_State L) {
    const char *name = lua::isstring(L, 1) ? lua::tostring(L, 1) : nullptr;
    if (!name) return 0;
    for (int i = 0; i < g_state.count; i++) {
        if (strcmp(g_state.buckets[i].name, name) == 0) {
            lua::pushnumber(L, (double)g_state.buckets[i].bytes);
            lua::pushnumber(L, (double)g_state.buckets[i].count);
            return 2;
        }
    }
    lua::pushnumber(L, 0);
    lua::pushnumber(L, 0);
    return 2;
}

int __fastcall luaGetAllocations(lua_State L) {
    bool has_bytes = lua::type(L, 1) == lua::TTABLE, has_count = lua::type(L, 2) == lua::TTABLE;
    for (int i = 0; i < g_state.count; i++) {
        const Bucket &b = g_state.buckets[i];
        if (has_bytes) {
            lua::pushstring(L, b.name);
            lua::pushnumber(L, (double)b.bytes);
            lua::settable(L, 1);
        }
        if (has_count) {
            lua::pushstring(L, b.name);
            lua::pushnumber(L, (double)b.count);
            lua::settable(L, 2);
        }
    }
    lua::pushnumber(L, g_state.count);
    return 1;
}

int __fastcall luaResetAllocations(lua_State L) {
    reset(g_state);
    return 0;
}

} // namespace

bool isOn() { return g_on; }
bool setOn(bool on) { return setTracking(on); }

bool install() {
    init(g_state);
    g_state.on_unknown = &logUnknown;
    static const uint8_t k_vararg[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C, 0x53, 0x56, 0x8B, 0xF1};
    g_vararg_ok = memcmp((const void *)ADDR_ADJUST_VARARGS, k_vararg, sizeof k_vararg) == 0;
    if (!g_vararg_ok) LOG("alloctrack: adjust_varargs is not the client's code; arg tables charged to the caller");
    return true; // the hook itself is installed on demand
}

void registerLua() {
    lua::registerFunction("DucielPerf_AllocTracking", &luaAllocTracking);
    lua::registerFunction("GetAddOnAllocations", &luaGetAddOnAllocations);
    lua::registerFunction("DucielPerf_GetAllocations", &luaGetAllocations);
    lua::registerFunction("DucielPerf_ResetAllocations", &luaResetAllocations);
}

} // namespace alloctrack
