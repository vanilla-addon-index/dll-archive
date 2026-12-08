// Frame method lookup cache (0.9.33): frame:Method() resolved once per class
// and name instead of on every call. The analysis is in methodcache_core.h.
//
//   0x7020B0  frame metatable __index, __fastcall(L) -> 1
//   0x702000  class method table lookup, __fastcall(L, name; table) -> 0/1, ret 4
//
// __index is replaced by: the client's own first steps (argument types, t[0],
// the object), then the memo; a miss runs the client's __index while the
// 0x702000 wrapper notes what the class tables answered, and the result is
// stored when it is provably the same for every later call (see
// methodcache::storable). The wrapper always runs the client's 0x702000.
//
// Both entries must hold the client's bytes (no other DLL hooking them),
// otherwise nothing is installed. The memo is emptied when a new Lua state
// starts (login screen, login, /reload): method refs belong to one state.
//
// Setting methodcache: on/off (live). Check mode (not saved): on every hit the
// client's lookup runs too, its value is kept and any difference is logged;
// /dperf methodcheck or DucielPerf_MethodCacheCheck.
//
// Lua:
//   DucielPerf_MethodCacheCheck([on]) -> 1 or nil
//   DucielPerf_GetMethodCacheStats([t]) -> t
//     installed, on, check, hits, nilHits, misses, stored, notStored, delegated,
//     evictions, clears, checked, mismatches, and notStored by reason:
//     nsNotWalked, nsUnbuilt, nsUnknown, nsFoundNil, nsOtherValue, nsTooLong, nsResults
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "methodcache_core.h"
#include "perf.h"

namespace perf {

Switch g_sw_methodcache;

namespace {

using methodcache::Memo;
using methodcache::Stats;
using methodcache::Walk;

constexpr uintptr_t ADDR_INDEX = 0x7020B0;
constexpr uintptr_t ADDR_LOOKUP = 0x702000;
constexpr uintptr_t FN_HASH_PATH = 0x64B3F0; // SStrHashPath, __stdcall(name)
constexpr uintptr_t FN_CMP_N = 0x64A480;     // SStrCmpN, __stdcall(a, b, max), 0 = equal
constexpr int T_LIGHTUSERDATA = 2, T_STRING = 4, T_TABLE = 5;

// push esi; mov edx,1; mov esi,ecx; call lua_type
const uint8_t k_index_bytes[] = {0x56, 0xBA, 0x01, 0x00, 0x00, 0x00, 0x8B, 0xF1, 0xE8, 0x43, 0x13, 0xFF, 0xFF};
// push ebp; mov ebp,esp; sub esp,8; push ebx; push esi; mov esi,[ebp+8]; cmp dword [esi+0x24],-1
const uint8_t k_lookup_bytes[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x53, 0x56, 0x8B, 0x75, 0x08, 0x83, 0x7E, 0x24, 0xFF};

Memo g_memo;
Stats g_st;
uint32_t g_global_state; // global_State of the memo's entries
volatile bool g_check;
bool g_recording; // a missed lookup is running the client's __index
Walk g_walk;

typedef int(__fastcall *IndexFn)(lua_State L);
typedef int(__fastcall *LookupFn)(lua_State L, const char *name, uint32_t table);
IndexFn o_index;
LookupFn o_lookup;

// --- Direct stack access (0.9.37) ---------------------------------------------------------
// lua_State: +0x08 top, +0x0C base (argument 1), +0x10 global_State (registry TObject at
// +0x30). luaH_getnum (0x6FA700, __fastcall(table, n) -> const TObject*) is the lookup
// lua_rawgeti itself makes; everything around it is done here as the client does it.
constexpr uintptr_t FN_GETNUM = 0x6FA700;
uint32_t *const TAINT_CUR = (uint32_t *)0xCEEAC0;
const uint32_t *const TAINT_ON = (const uint32_t *)0xCEEAC4;
const methodcache::Taint k_taint = {TAINT_CUR, TAINT_ON};

inline const uint32_t *getnum(uint32_t table, int n) {
    return fn<const uint32_t *(__fastcall *)(uint32_t, int)>(FN_GETNUM)(table, n);
}
inline uint32_t *stackTop(uint32_t L) { return (uint32_t *)(uintptr_t)rd<uint32_t>(L + 8); }
inline void bumpTop(uint32_t L) { *(uint32_t *)(uintptr_t)(L + 8) += 0x10; }

// The value on top of the stack (lua_State +8 = top, 16-byte TObjects: tag +0, value +8).
inline uint32_t topTag(lua_State L) { return rd<uint32_t>(rd<uint32_t>((uint32_t)(uintptr_t)L + 8) - 0x10); }
inline uint32_t topValue(lua_State L) { return rd<uint32_t>(rd<uint32_t>((uint32_t)(uintptr_t)L + 8) - 0x08); }

// The registry ref 0x702000 pushed for `name` from `table` (its own walk, read only).
bool findRef(const char *name, uint32_t table, uint32_t *ref) {
    uint32_t mask = rd<uint32_t>(table + 0x24);
    if (mask == 0xFFFFFFFF) return false;
    uint32_t hash = fn<uint32_t(__stdcall *)(const char *)>(FN_HASH_PATH)(name);
    uint32_t bucket = rd<uint32_t>(table + 0x1C) + (hash & mask) * 12;
    uint32_t link = rd<uint32_t>(bucket);
    for (uint32_t node = rd<uint32_t>(bucket + 8); node && !(node & 1); node = rd<uint32_t>(node + link + 4)) {
        if (rd<uint32_t>(node) == hash &&
            fn<int(__stdcall *)(const char *, const char *, uint32_t)>(FN_CMP_N)(rd<const char *>(node + 0x14), name,
                                                                                0x7FFFFFFF) == 0) {
            *ref = rd<uint32_t>(node + 0x18);
            return true;
        }
    }
    return false;
}

int __fastcall lookupDetour(lua_State L, const char *name, uint32_t table) {
    if (!g_recording) return o_lookup(L, name, table);
    g_walk.walked = true;
    if (rd<uint32_t>(table + 0x24) == 0xFFFFFFFF && !g_walk.unbuilt) {
        g_walk.unbuilt = true;
        g_walk.unbuilt_table = table;
    }
    int r = o_lookup(L, name, table);
    if (r) {
        uint32_t ref = 0;
        if (findRef(name, table, &ref) && ref) g_walk.ref = ref;
        else g_walk.unknown = true;
    }
    return r;
}

void logMismatch(uint32_t vtbl, const char *name, uint32_t ref, uint32_t tag, uint32_t value, uint32_t ctag,
                 uint32_t cvalue) {
    if (g_st.mismatches <= 20)
        LOG("methodcache: MISMATCH class vtable 0x%08X, \"%s\": cache ref %u gave %u/0x%08X, client %u/0x%08X "
            "(client's kept, entry dropped)",
            vtbl, name, ref, tag, value, ctag, cvalue);
}

int __fastcall indexDetour(lua_State L) {
    if (g_recording) g_walk.unknown = true; // a lookup inside a lookup: keep neither
    if (!g_sw_methodcache.on || g_recording) return o_index(L);
    // The client's first steps, read directly (0.9.37): lua_type(1) == table,
    // lua_type(2) == string, t[0] (lua_rawgeti: its only lasting effect is the
    // taint owner) a light userdata, the object's name string. Any other shape:
    // the client's code, which does all of it again (the same taint owner).
    uint32_t Lp = (uint32_t)(uintptr_t)L;
    uint32_t top = rd<uint32_t>(Lp + 8), base = rd<uint32_t>(Lp + 0x0C);
    if (top < base + 0x20 || rd<uint32_t>(base) != T_TABLE || rd<uint32_t>(base + 0x10) != T_STRING) {
        g_st.delegated++;
        return o_index(L);
    }
    const uint32_t *slot = getnum(rd<uint32_t>(base + 8), 0);
    if (slot[0] != T_LIGHTUSERDATA) {
        g_st.delegated++;
        return o_index(L);
    }
    methodcache::readTaint(slot, k_taint);
    uint32_t obj = slot[2];
    if (!obj) {
        g_st.delegated++;
        return o_index(L);
    }
    uint32_t ts = rd<uint32_t>(base + 0x18); // TString: len +0x0C, bytes +0x10
    const char *name = (const char *)(uintptr_t)(ts + 0x10);
    uint32_t vtbl = rd<uint32_t>(obj);
    uint32_t nm = ts + 0x10;
    uint32_t len = rd<uint32_t>(ts + 0x0C);

    uint32_t g = rd<uint32_t>(Lp + 0x10);
    if (g != g_global_state) {
        g_memo.clear();
        g_global_state = g;
        g_st.clears++;
    }

    const methodcache::Entry *e = g_memo.find(vtbl, nm, len);
    if (e) {
        if (!g_check) {
            // What lua_rawgeti(L, REGISTRYINDEX, ref) / lua_pushnil(L) push.
            if (e->ref) {
                methodcache::pushCopy(stackTop(Lp), getnum(rd<uint32_t>(g + 0x38), (int)e->ref), k_taint);
                g_st.hits++;
            } else {
                methodcache::pushNil(stackTop(Lp), k_taint);
                g_st.nil_hits++;
            }
            bumpTop(Lp);
            return 1;
        }
        // Check mode: what the cache would push, then the client's answer.
        uint32_t ref = e->ref, tag = 0, value = 0;
        if (ref) { // the slot the fast path would copy (read only: no push, no taint change)
            const uint32_t *src = getnum(rd<uint32_t>(g + 0x38), (int)ref);
            tag = src[0], value = src[2];
        }
        int r = o_index(L);
        g_st.checked++;
        uint32_t ctag = topTag(L), cvalue = topValue(L);
        if (ctag != tag || (tag && cvalue != value)) {
            g_st.mismatches++;
            logMismatch(vtbl, name, ref, tag, value, ctag, cvalue);
            g_memo.remove(e);
        }
        return r;
    }

    // Miss: the client's lookup, watching its class tables.
    g_st.misses++;
    g_walk = Walk{};
    g_recording = true;
    int r = o_index(L);
    g_recording = false;
    uint32_t ref = 0;
    methodcache::Reason why = r != 1 ? methodcache::R_RESULTS : methodcache::storable(g_walk, topTag(L) == 0, &ref);
    if (why == methodcache::STORE && !g_memo.put(vtbl, nm, len, ref, g_st)) why = methodcache::R_TOO_LONG;
    if (why == methodcache::STORE) {
        g_st.stored++;
    } else {
        g_st.not_stored++;
        // The first few of each reason, to see which classes and names they are.
        if (++g_st.not_stored_by[why] <= 5)
            LOG("methodcache: not stored (%s): class vtable 0x%08X, \"%.60s\", unbuilt table 0x%08X",
                methodcache::reasonName(why), vtbl, name, g_walk.unbuilt_table);
    }
    return r;
}

void logStats(const char *why) {
    const Stats &s = g_st;
    LOG("methodcache: stats (%s): %u hits, %u nil hits, %u misses, %u stored, %u not stored, %u delegated, "
        "%u evictions, %u clears, %u checked, %u mismatches",
        why, s.hits, s.nil_hits, s.misses, s.stored, s.not_stored, s.delegated, s.evictions, s.clears, s.checked,
        s.mismatches);
    if (s.not_stored)
        LOG("methodcache:   not stored: %u no 0x702000 call, %u table not built, %u ref unknown, %u method but nil, "
            "%u value from elsewhere, %u name too long, %u result count",
            s.not_stored_by[methodcache::R_NOT_WALKED], s.not_stored_by[methodcache::R_UNBUILT],
            s.not_stored_by[methodcache::R_UNKNOWN], s.not_stored_by[methodcache::R_FOUND_NIL],
            s.not_stored_by[methodcache::R_OTHER_VALUE], s.not_stored_by[methodcache::R_TOO_LONG],
            s.not_stored_by[methodcache::R_RESULTS]);
}

using lua::setField;

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    const Stats &s = g_st;
    setField(L, 1, "installed", g_sw_methodcache.installed ? 1 : 0);
    setField(L, 1, "on", g_sw_methodcache.active() ? 1 : 0);
    setField(L, 1, "check", g_check ? 1 : 0);
    setField(L, 1, "hits", s.hits);
    setField(L, 1, "nilHits", s.nil_hits);
    setField(L, 1, "misses", s.misses);
    setField(L, 1, "stored", s.stored);
    setField(L, 1, "notStored", s.not_stored);
    setField(L, 1, "delegated", s.delegated);
    setField(L, 1, "evictions", s.evictions);
    setField(L, 1, "clears", s.clears);
    setField(L, 1, "checked", s.checked);
    setField(L, 1, "mismatches", s.mismatches);
    setField(L, 1, "nsNotWalked", s.not_stored_by[methodcache::R_NOT_WALKED]);
    setField(L, 1, "nsUnbuilt", s.not_stored_by[methodcache::R_UNBUILT]);
    setField(L, 1, "nsUnknown", s.not_stored_by[methodcache::R_UNKNOWN]);
    setField(L, 1, "nsFoundNil", s.not_stored_by[methodcache::R_FOUND_NIL]);
    setField(L, 1, "nsOtherValue", s.not_stored_by[methodcache::R_OTHER_VALUE]);
    setField(L, 1, "nsTooLong", s.not_stored_by[methodcache::R_TOO_LONG]);
    setField(L, 1, "nsResults", s.not_stored_by[methodcache::R_RESULTS]);
    return 1;
}

// Argument 1: number (0 = off) or boolean; nil = off; none = query.
int __fastcall luaCheck(lua_State L) {
    if (g_sw_methodcache.installed && lua::gettop(L) >= 1) {
        int t = lua::type(L, 1);
        bool on = t == lua::TNIL         ? false
                  : t == lua::TBOOLEAN   ? lua::toboolean(L, 1)
                  : lua::isnumber(L, 1) ? lua::tonumber(L, 1) != 0
                                         : g_check;
        if (on != g_check) {
            if (!on) logStats("check mode off");
            g_check = on;
            LOG("methodcache: check mode %s", on ? "on" : "off");
        }
    }
    if (g_check) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

} // namespace

bool installMethodCache() {
    int mode = config_int("methodcache", 1);
    if (!mode) {
        LOG("perf: methodcache not installed (methodcache=0 in ducielperf.cfg)");
        return false;
    }
    if (memcmp((const void *)ADDR_INDEX, k_index_bytes, sizeof k_index_bytes) != 0 ||
        memcmp((const void *)ADDR_LOOKUP, k_lookup_bytes, sizeof k_lookup_bytes) != 0) {
        LOG("methodcache: frame __index (0x7020B0) or method lookup (0x702000) already changed by another DLL: "
            "not installed");
        return false;
    }
    if (!hook(ADDR_LOOKUP, &lookupDetour, &o_lookup, "method table lookup")) return false;
    if (!hook(ADDR_INDEX, &indexDetour, &o_index, "frame __index")) {
        hook_remove(ADDR_LOOKUP);
        return false;
    }
    g_sw_methodcache.installed = g_sw_methodcache.on = true;
    LOG("methodcache: installed");
    return true;
}

bool setMethodCache(bool on) {
    if (!g_sw_methodcache.installed) return !on;
    if (on != g_sw_methodcache.on) {
        if (!on) logStats("switched off");
        g_memo.clear(); // the next lookups refill it (refs stay valid, but start clean)
        g_sw_methodcache.on = on;
        LOG("methodcache: %s", on ? "on" : "off (client's lookup)");
    }
    return true;
}

void methodCacheNewState() {
    if (!g_sw_methodcache.installed) return;
    if (g_st.hits + g_st.misses) logStats("new Lua state");
    g_memo.clear();
    g_global_state = 0;
    g_st.clears++;
}

void registerMethodCacheLua() {
    lua::registerFunction("DucielPerf_GetMethodCacheStats", &luaStats);
    lua::registerFunction("DucielPerf_MethodCacheCheck", &luaCheck);
}

} // namespace perf
