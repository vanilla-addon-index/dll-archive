// Lua string speedups. Port of WeirdUtils src/weirdperformance/luastr.zig
// and luavm.zig.
//
// 1. matchclass (0x7FC930), used by every %a %d %s %w ... in patterns: the
//    client's version goes through the CRT locale functions. Replaced by a
//    256-entry table built from the original function on first use, so the
//    results are identical.
// 2. string.find / string.gsub / the string.gfind iterator: find the longest
//    run of literal characters the pattern requires; if it does not appear
//    in the subject, the pattern cannot match and we return the "no match"
//    result immediately. Removes the expensive backtracking addons trigger
//    when parsing every chat/combat-log line. Only ever short-circuits when a
//    required literal is provably absent; anything unusual goes to the real
//    matcher.
// 3. luaS_newlstr (0x6F9D00), which interns every Lua string: compare the
//    stored hash before comparing bytes.
// 4. (0.9.34) string.gsub and the string.gfind iterator with a plain-text
//    pattern (no special character): a substring search instead of the
//    pattern matcher (strlit_core.h). Own switch: strlit.
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "pattern_prefilter.h"
#include "strlit_core.h"
#include "perf.h"

namespace perf {
namespace {

// --- 1. matchclass -----------------------------------------------------------------

constexpr uintptr_t ADDR_MATCHCLASS = 0x7FC930; // __fastcall(c, classLetter) -> 0/1

typedef uint32_t(__fastcall *MatchClassFn)(uint32_t c, uint32_t cl);
MatchClassFn o_matchClass;

uint16_t g_class_table[256];
bool g_class_table_ready;

struct ClassBit {
    char letter;
    uint16_t bit;
};
const ClassBit CLASS_BITS[] = {{'a', 1},  {'c', 2},   {'d', 4},   {'l', 8},  {'p', 16},
                               {'s', 32}, {'u', 64}, {'w', 128}, {'x', 256}};

void buildClassTable() {
    for (const ClassBit &cb : CLASS_BITS)
        for (uint32_t c = 0; c < 256; c++)
            if (o_matchClass(c, (uint32_t)cb.letter)) g_class_table[c] |= cb.bit;
    g_class_table_ready = true;
}

uint32_t __fastcall matchClassDetour(uint32_t c, uint32_t cl) {
    if (!g_sw_strings.on) return o_matchClass(c, cl);
    if (!g_class_table_ready) buildClassTable(); // Lua runs on one thread
    uint32_t lc = cl | 0x20;
    bool upper = cl >= 'A' && cl <= 'Z'; // %A %D ... = complement
    bool m;
    if (lc == 'z') {
        m = c == 0; // %z: the zero byte
    } else {
        uint16_t bit;
        switch (lc) {
        case 'a': bit = 1; break;
        case 'c': bit = 2; break;
        case 'd': bit = 4; break;
        case 'l': bit = 8; break;
        case 'p': bit = 16; break;
        case 's': bit = 32; break;
        case 'u': bit = 64; break;
        case 'w': bit = 128; break;
        case 'x': bit = 256; break;
        default: return cl == c ? 1 : 0; // not a class: literal comparison
        }
        m = c < 256 && (g_class_table[c] & bit) != 0;
    }
    return (upper ? !m : m) ? 1 : 0;
}

// --- 2. Literal prefilter ----------------------------------------------------------

constexpr uintptr_t ADDR_STR_FIND = 0x7FC3B0;
constexpr uintptr_t ADDR_STR_GFIND_ITER = 0x7FCFF0; // iterator closure: subject/pattern are upvalues
constexpr uintptr_t ADDR_STR_GSUB = 0x7FD0E0;
constexpr int GFIND_SUBJ_IDX = -10002; // upvalue 1 (GLOBALSINDEX - 1)
constexpr int GFIND_PAT_IDX = -10003;  // upvalue 2
constexpr int LUA_TSTRING = 4;

inline size_t strLen(lua_State L, int i) { return fn<size_t(__fastcall *)(lua_State, int)>(0x6F36E0)(L, i); }
inline void pushValue(lua_State L, int i) { fn<void(__fastcall *)(lua_State, int)>(0x6F3350)(L, i); }

// Argument i (1-based, a real stack slot) when it is a string, read from the stack
// directly as methodcache does (lua_State +0x08 top, +0x0C base; 16-byte TObjects,
// tag +0, TString* +8; TString len +0x0C, bytes +0x10). Same answers as lua_type /
// lua_tostring / lua_strlen on a string, without the three API calls each.
struct Str {
    const char *s;
    size_t n;
};
inline bool argStr(lua_State L, int i, Str *out) {
    uint32_t Lp = (uint32_t)(uintptr_t)L;
    uint32_t o = rd<uint32_t>(Lp + 0x0C) + (uint32_t)(i - 1) * 0x10;
    if (o >= rd<uint32_t>(Lp + 0x08) || rd<uint32_t>(o) != LUA_TSTRING) return false;
    uint32_t ts = rd<uint32_t>(o + 8);
    out->s = (const char *)(uintptr_t)(ts + 0x10);
    out->n = rd<uint32_t>(ts + 0x0C);
    return true;
}
// Number of arguments (lua_gettop).
inline int argCount(lua_State L) {
    uint32_t Lp = (uint32_t)(uintptr_t)L;
    return (int)((rd<uint32_t>(Lp + 0x08) - rd<uint32_t>(Lp + 0x0C)) / 0x10);
}

// True if the pattern provably cannot match the subject (see pattern_prefilter.h).
// `anchored`: find/gsub treat a leading '^' as an anchor, gfind does not.
// Strings only: avoid number-to-string coercion inside a detour.
bool cannotMatch(lua_State L, int subj, int pat, bool anchored) {
    Str s, p;
    if (subj > 0 && pat > 0) { // stack arguments (find, gsub)
        if (!argStr(L, subj, &s) || !argStr(L, pat, &p)) return false;
    } else { // upvalues (the gfind iterator): through the API
        if (lua::type(L, subj) != LUA_TSTRING || lua::type(L, pat) != LUA_TSTRING) return false;
        s.s = lua::tostring(L, subj);
        p.s = lua::tostring(L, pat);
        if (!s.s || !p.s) return false;
        s.n = strLen(L, subj);
        p.n = strLen(L, pat);
    }
    return prefilter::prefilterRejects(s.s, s.n, p.s, p.n, anchored);
}

// Lua C functions take L in ECX; EDX is passed through unchanged.
typedef int(__fastcall *LuaFn)(lua_State L, int edx);
LuaFn o_strFind, o_strGfindIter, o_strGsub;
uint32_t g_plain_gsub, g_plain_gfind, g_rejected;

int __fastcall strFindDetour(lua_State L, int edx) {
    if (g_sw_strings.on && cannotMatch(L, 1, 2, true)) {
        g_rejected++;
        lua::pushnil(L);
        return 1;
    }
    return o_strFind(L, edx);
}

// --- 2b. Plain-text gsub / gfind (0.9.34, strlit_core.h) --------------------------------

constexpr int GFIND_POS_IDX = -10004; // upvalue 3: where the next search starts
inline void pushlstring(lua_State L, const char *s, size_t n) {
    fn<void(__fastcall *)(lua_State, const char *, size_t)>(0x6F3840)(L, s, n);
}
inline void replace(lua_State L, int i) { fn<void(__fastcall *)(lua_State, int)>(0x6F32B0)(L, i); }

strlit::Buf g_out; // gsub result; Lua runs on one thread

// Pattern at index i if it is a non-empty plain string, else nullptr.
const char *plainPattern(lua_State L, int i, size_t *n) {
    if (lua::type(L, i) != LUA_TSTRING) return nullptr;
    const char *p = lua::tostring(L, i);
    if (!p) return nullptr;
    *n = strlen(p); // luaL_checkstring: the pattern ends at its first zero byte
    return *n && strlit::isPlain(p, *n) ? p : nullptr;
}

// gsub(s, p, r) with s, p, r strings, p plain, r without '%', no 4th argument.
bool plainGsub(lua_State L) {
    int top = argCount(L);
    if (top < 3 || (top >= 4 && lua::type(L, 4) != lua::TNIL)) return false;
    Str ss, ps, rs;
    if (!argStr(L, 1, &ss) || !argStr(L, 2, &ps) || !argStr(L, 3, &rs)) return false;
    size_t pn = strlen(ps.s); // luaL_checkstring: the pattern ends at its first zero byte
    if (!pn || !strlit::isPlain(ps.s, pn)) return false;
    const char *p = ps.s, *r = rs.s, *s = ss.s;
    size_t rn = rs.n, sn = ss.n;
    if (memchr(r, '%', rn)) return false;
    uint32_t n = strlit::gsub(s, sn, p, pn, r, rn, g_out);
    if (g_out.failed) return false; // out of memory: the client's code reports it its own way
    pushlstring(L, g_out.data ? g_out.data : "", g_out.len);
    lua::pushnumber(L, n);
    if (g_out.cap > (4u << 20)) { // do not keep a big buffer around
        free(g_out.data);
        g_out = strlit::Buf();
    }
    g_plain_gsub++;
    return true;
}

// The gfind iterator with a plain pattern; returns its result count, or -1 to
// let the client's iterator run.
int plainGfind(lua_State L) {
    if (lua::type(L, GFIND_SUBJ_IDX) != LUA_TSTRING || lua::type(L, GFIND_POS_IDX) != 3 /* number */) return -1;
    size_t pn;
    const char *p = plainPattern(L, GFIND_PAT_IDX, &pn);
    if (!p) return -1;
    const char *s = lua::tostring(L, GFIND_SUBJ_IDX);
    if (!s) return -1;
    size_t sn = strLen(L, GFIND_SUBJ_IDX);
    double pos = lua::tonumber(L, GFIND_POS_IDX);
    g_plain_gfind++;
    if (!(pos >= 0) || pos > (double)sn) return 0; // past the end: nothing more (as the client's loop)
    ptrdiff_t q = strlit::find(s, sn, (size_t)pos, p, pn);
    if (q < 0) return 0;
    lua::pushnumber(L, (double)((size_t)q + pn)); // the match is never empty: next search after it
    replace(L, GFIND_POS_IDX);
    pushlstring(L, s + q, pn);
    return 1;
}

int __fastcall strGfindIterDetour(lua_State L, int edx) {
    if (g_sw_strings.on) {
        if (g_sw_strlit.on) {
            int r = plainGfind(L);
            if (r >= 0) return r;
        }
        if (cannotMatch(L, GFIND_SUBJ_IDX, GFIND_PAT_IDX, false)) {
            g_rejected++;
            lua::pushnil(L);
            return 1;
        }
    }
    return o_strGfindIter(L, edx);
}

int __fastcall strGsubDetour(lua_State L, int edx) {
    if (g_sw_strings.on) {
        if (g_sw_strlit.on && plainGsub(L)) return 2;
        if (cannotMatch(L, 1, 2, true)) { // no match: (subject, 0)
            g_rejected++;
            pushValue(L, 1);
            lua::pushnumber(L, 0);
            return 2;
        }
    }
    return o_strGsub(L, edx);
}

using lua::setField;

// DucielPerf_GetStringStats([t]) -> t: plainGsub, plainGfind, rejected (no-match shortcut)
int __fastcall luaStringStats(lua_State L) {
    lua::statsTable(L);
    setField(L, 1, "plainGsub", g_plain_gsub);
    setField(L, 1, "plainGfind", g_plain_gfind);
    setField(L, 1, "rejected", g_rejected);
    return 1;
}

// --- 3. luaS_newlstr -------------------------------------------------------------------

constexpr uintptr_t ADDR_NEWLSTR = 0x6F9D00;       // __fastcall(L, str, [len]) -> TString*
constexpr uintptr_t FN_CREATE_TSTRING = 0x6F9D90; // __fastcall(L, str, [len, hash])

typedef uint32_t(__fastcall *NewLStrFn)(uint32_t L, const uint8_t *str, uint32_t len);
NewLStrFn o_newlstr;

uint32_t __fastcall newlstrDetour(uint32_t L, const uint8_t *str, uint32_t len) {
    if (!g_sw_strings.on) return o_newlstr(L, str, len);
    // Lua 5.0 string hash
    uint32_t h = len;
    uint32_t step = (len >> 5) + 1;
    for (uint32_t l1 = len; l1 >= step; l1 -= step) h ^= (h << 5) + (h >> 2) + str[l1 - 1];

    uint32_t g = rd<uint32_t>(L + 0x10);        // global_State
    uint32_t table = rd<uint32_t>(g + 0x04);    // strt.hash
    uint32_t size = rd<uint32_t>(g + 0x0C);     // strt.size (power of two)
    for (uint32_t ts = rd<uint32_t>(table + (h & (size - 1)) * 4); ts; ts = rd<uint32_t>(ts)) {
        // TString: next +0, hash +8, len +0x0C, bytes +0x10
        if (rd<uint32_t>(ts + 0x0C) == len && rd<uint32_t>(ts + 0x08) == h &&
            (len == 0 || memcmp(str, (const void *)(uintptr_t)(ts + 0x10), len) == 0))
            return ts;
    }
    return fn<uint32_t(__fastcall *)(uint32_t, const uint8_t *, uint32_t, uint32_t)>(FN_CREATE_TSTRING)(L, str, len, h);
}

} // namespace

Switch g_sw_strings, g_sw_strlit;

bool installStrings() {
    if (!config_int("luastrings", 1)) {
        LOG("perf: Lua strings left unchanged (luastrings=0 in ducielperf.cfg)");
        return false;
    }
    bool ok = hook(ADDR_MATCHCLASS, &matchClassDetour, &o_matchClass, "matchclass");
    ok &= hook(ADDR_STR_FIND, &strFindDetour, &o_strFind, "string.find");
    ok &= hook(ADDR_STR_GFIND_ITER, &strGfindIterDetour, &o_strGfindIter, "string.gfind iterator");
    ok &= hook(ADDR_STR_GSUB, &strGsubDetour, &o_strGsub, "string.gsub");
    ok &= hook(ADDR_NEWLSTR, &newlstrDetour, &o_newlstr, "luaS_newlstr");
    g_sw_strings.installed = g_sw_strings.on = ok;
    // Plain-text gsub/gfind ride the same hooks; their own switch (strlit) can be turned off alone.
    g_sw_strlit.installed = ok;
    g_sw_strlit.on = ok && config_int("strlit", 1) != 0;
    return ok;
}

void registerStringsLua() { lua::registerFunction("DucielPerf_GetStringStats", &luaStringStats); }

} // namespace perf
