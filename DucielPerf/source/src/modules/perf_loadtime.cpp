// UI load time by addon and file (0.9.49). What is timed and how: loadtime_core.h.
//
// From each new in-game Lua state (login, /reload: loadTimeBegin, from the
// Player_LoadScriptFunctions detour) to the first frame in the world
// (loadTimeOnSceneEnd), the addon loader, the .lua file loader and
// luaL_loadbuffer are timed on the main thread. When the world shows,
// Logs\ducielperf.log gets the UI load split, the addons with the most time
// and the slowest files. Outside that window the detours only pass through,
// except the script runner while `scripttime` is on (0.9.56, scripttime_core.h):
// every frame script run in play is charged to its function (used by PerfLog).
//
// Lua API (0.9.56):
//   DucielPerf_ScriptTiming([on]) -> on            query, or switch on/off (not saved)
//   DucielPerf_GetScriptStats([timeT [, callsT [, maxT [, ownerT]]]]) -> n, totalMs, totalRuns
//       per function "<file>:<line>": exclusive ms, runs, slowest run (ms), owning addon;
//       pass the same tables every time to avoid creating garbage
//   DucielPerf_GetScriptOwners([timeT [, callsT]]) -> n      the same by addon
//   DucielPerf_GetScriptWorst() -> ms, "<file>:<line>", addon   slowest single run since
//       the last call (nothing when none), then starts over: call it once per frame to
//       name the handler of a slow frame
//   DucielPerf_ResetScriptStats()
// Counts start over at each login and /reload; the session's top functions are
// written to Logs\ducielperf.log then.
#include <windows.h>

#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "loadtime_core.h"
#include "prologue_core.h"
#include "scripttime_core.h"
#include "luacache_core.h"
#include "perf.h"
#include "../core/timing.h"

namespace perf {

Switch g_sw_scripttime;

namespace {

constexpr uintptr_t ADDR_ADDON = 0x51F240, ADDR_FILE = 0x704BC0, ADDR_LOADBUFFER = 0x6F5690, ADDR_SCRIPT = 0x702710, ADDR_TOC = 0x6EDB90,
                    ADDR_SCRIPT0 = 0x702690, // 0.9.66: the runner of scripts without arguments (below)
                    ADDR_EXISTS = 0x648A30;
const uint8_t k_addon[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x90, 0x01, 0x00, 0x00};
const uint8_t k_file[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x10, 0x01, 0x00, 0x00, 0x56, 0x57, 0x8B, 0xF1};
const uint8_t k_loadbuffer[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x8B, 0x45, 0x08, 0x83, 0xF8, 0x03};
// push ebp; mov ebp,esp; mov eax,[0xCEEAC4] (both runners)
const uint8_t k_script[] = {0x55, 0x8B, 0xEC, 0xA1, 0xC4, 0xEA, 0xCE, 0x00};
const uint8_t k_toc[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xF8, 0xE6, 0x7F, 0x00};
const uint8_t k_exists[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x04, 0x01, 0x00, 0x00, 0x8B, 0x4D, 0x0C};
constexpr int TOP = 15;

typedef uint32_t(__fastcall *AddonFn)(const char *name, uint32_t flag, uint32_t arg);
typedef uint32_t(__fastcall *FileFn)(const char *path, uint32_t edx, uint32_t status);
AddonFn o_addon;
FileFn o_file;
LoadBufferFn o_loadbuffer;
typedef uint32_t(__cdecl *ScriptFn)(uint32_t obj, uint32_t ref, const char *fmt, void *va);
ScriptFn o_script;
// 0.9.66: 0x702690 __thiscall(obj, record), ret 4: runs a script without arguments (an event
// without arguments from FrameScript_SignalEvent 0x703E50: PARTY_MEMBERS_CHANGED, the roster
// events...; and 25 other callers in the frame classes) through 0x704D50, which calls the Lua
// function itself: 0x702710 is not involved, so before 0.9.66 scripttime missed these runs.
// Same record as 0x702710's: +0 function ref, +4 owning addon's name.
typedef uint32_t(__fastcall *Script0Fn)(uint32_t obj, uint32_t edx, uint32_t ref);
Script0Fn o_script0;
typedef uint32_t(__fastcall *TocFn)(const char *path, void *md5, void *info);
typedef uint32_t(__stdcall *ExistsFn)(const char *path, uint32_t flag);
TocFn o_toc;
ExistsFn o_exists;
int g_in_script;

loadtime::Tally g_t;
loadtime::Handlers *g_h; // 0.9.55
bool g_installed, g_window;
DWORD g_tid;
int64_t g_start;
int g_in_file;
scripttime::State *g_st; // 0.9.56
int64_t g_file_compile; // compiling inside the current file
int64_t g_xml_compile;  // compiling outside files (XML scripts...)

inline int64_t now() { return timing::now(); }
using timing::ms;
inline bool timing() { return g_window && timing::threadId() == g_tid; }

uint32_t __fastcall addonDetour(const char *name, uint32_t flag, uint32_t arg) {
    if (!timing() || !name) return o_addon(name, flag, arg);
    g_t.addonBegin(name, now());
    uint32_t r = o_addon(name, flag, arg);
    g_t.addonEnd(now());
    return r;
}

uint32_t __fastcall fileDetour(const char *path, uint32_t edx, uint32_t status) {
    if (!timing() || !path || g_in_file) return o_file(path, edx, status);
    g_in_file++;
    g_file_compile = 0;
    int64_t t = now();
    uint32_t r = o_file(path, edx, status);
    int64_t d = now() - t;
    g_in_file--;
    g_t.file(path, d, g_file_compile);
    return r;
}

int __fastcall loadBufferDetour(void *L, const char *buf, uint32_t size, const char *name) {
    if (!timing()) return luaCacheLoad(L, buf, size, name, o_loadbuffer);
    int64_t t = now();
    int r = luaCacheLoad(L, buf, size, name, o_loadbuffer);
    int64_t d = now() - t;
    if (g_in_file) g_file_compile += d;
    else g_xml_compile += d;
    return r;
}

// Which function a script runs: the one the runner fetches, lua_rawgeti(L,
// registry, [ref]) (0x6F3BC0) (0.9.55). Its Proto, source TString and line;
// null when it is not a Lua function.
const void *scriptProto(uint32_t ref, const void **source, int *line) {
    lua_State L = lua::getContext();
    typedef void(__fastcall * RawGetI)(lua_State, int, int);
    ((RawGetI)0x6F3BC0)(L, -10000, *(const int *)(uintptr_t)ref);
    const void *p = luacache::topProto(L);
    if (p) {
        *source = luacache::rd<const void *>(p, luacache::off::P_SOURCE);
        *line = luacache::rd<int>(p, luacache::off::P_LINEDEFINED);
    }
    lua::settop(L, -2);
    return p;
}

// The script record: +0 function ref, +4 the owning addon's name (the
// client's context word 0xCEEAC0 while it runs); null for the Blizzard UI.
inline const char *scriptOwner(uint32_t ref) { return *(const char *const *)(uintptr_t)(ref + 4); }

// 0.9.56: a script run in play, charged to its function.
uint32_t playScript(uint32_t obj, uint32_t ref, const char *fmt, void *va) {
    const void *source = nullptr;
    int line = 0;
    const char *owner = scriptOwner(ref);
    const void *p = scriptProto(ref, &source, &line);
    int i = p && source ? g_st->resolve(p, source, (const char *)source + luacache::off::TS_DATA, line, owner)
                        : g_st->other(owner);
    g_st->enter(i, now());
    uint32_t r = o_script(obj, ref, fmt, va);
    g_st->leave(now());
    return r;
}

// 0.9.66: the same for 0x702690.
uint32_t __fastcall script0Detour(uint32_t obj, uint32_t edx, uint32_t ref) {
    if (!g_window) {
        if (!g_sw_scripttime.on || !ref || !g_st || timing::threadId() != g_tid) return o_script0(obj, edx, ref);
        const void *source = nullptr;
        int line = 0;
        const char *owner = scriptOwner(ref);
        const void *p = scriptProto(ref, &source, &line);
        int i = p && source ? g_st->resolve(p, source, (const char *)source + luacache::off::TS_DATA, line, owner)
                            : g_st->other(owner);
        g_st->enter(i, now());
        uint32_t r = o_script0(obj, edx, ref);
        g_st->leave(now());
        return r;
    }
    if (g_in_script || g_in_file || timing::threadId() != g_tid) return o_script0(obj, edx, ref);
    const void *fsource = nullptr;
    int fline = 0;
    if (ref && g_h && !scriptProto(ref, &fsource, &fline)) fsource = nullptr;
    g_in_script++;
    int64_t t = now();
    uint32_t r = o_script0(obj, edx, ref);
    int64_t d = now() - t;
    g_in_script--;
    g_t.script(d);
    g_t.ownScript(ref ? scriptOwner(ref) : nullptr, d);
    if (fsource && g_h) g_h->add((const char *)fsource + luacache::off::TS_DATA, fline, d);
    return r;
}

uint32_t __cdecl scriptDetour(uint32_t obj, uint32_t ref, const char *fmt, void *va) {
    if (!g_window) {
        if (g_sw_scripttime.on && ref && g_st && timing::threadId() == g_tid) return playScript(obj, ref, fmt, va);
        return o_script(obj, ref, fmt, va);
    }
    if (g_in_script || g_in_file || timing::threadId() != g_tid) return o_script(obj, ref, fmt, va);
    const void *fsource = nullptr;
    int fline = 0;
    if (ref && g_h && !scriptProto(ref, &fsource, &fline)) fsource = nullptr;
    g_in_script++;
    int64_t t = now();
    uint32_t r = o_script(obj, ref, fmt, va);
    int64_t d = now() - t;
    g_in_script--;
    g_t.script(d);
    g_t.ownScript(ref ? scriptOwner(ref) : nullptr, d);
    if (fsource && g_h) g_h->add((const char *)fsource + luacache::off::TS_DATA, fline, d);
    return r;
}

uint32_t __fastcall tocDetour(const char *path, void *md5, void *info) {
    if (!timing()) return o_toc(path, md5, info);
    int64_t t = now();
    uint32_t r = o_toc(path, md5, info);
    g_t.toc(now() - t);
    return r;
}

uint32_t __stdcall existsDetour(const char *path, uint32_t flag) {
    if (!timing()) return o_exists(path, flag);
    int64_t t = now();
    uint32_t r = o_exists(path, flag);
    g_t.exists(now() - t);
    return r;
}

void report() {
    double total = ms(now() - g_start);
    const double addons = ms(g_t.addons), outside = ms(g_t.outside);
    LOG("loadtime: UI load %.1f s; addon loads %.1f s, other .lua files (FrameXML...) %.1f s, the rest %.1f s "
        "(XML, events, terrain, server); compiling %.1f s in .lua files + %.1f s elsewhere; scripts run %.1f s",
        total / 1000.0, addons / 1000.0, outside / 1000.0, (total - addons - outside) / 1000.0,
        ms(g_t.compile) / 1000.0, ms(g_xml_compile) / 1000.0, ms(g_t.scripts) / 1000.0);
    if (g_t.anyAddon) {
        double before = ms(g_t.firstAddon - g_start), after = ms(now() - g_t.lastAddonEnd);
        LOG("loadtime: phases: %.2f s before the first addon (Blizzard UI), %.2f s from the first to the last addon, "
            "%.2f s after it until the world shows",
            before / 1000.0, ms(g_t.lastAddonEnd - g_t.firstAddon) / 1000.0, after / 1000.0);
    }
    int top[TOP];
    int n = g_t.top(top, TOP);
    LOG("loadtime: most time (own time; .lua files, of it compiling; SavedVariables; scripts run: events, OnLoad; the rest is mostly XML):");
    for (int i = 0; i < n; i++) {
        const loadtime::Entry &e = g_t.e[top[i]];
        LOG("loadtime:   %7.0f ms  %-28s lua %6.0f (compile %5.0f)  saved vars %5.0f  scripts %6.0f  other %6.0f  %u files; in TOC loader %6.0f, file checks %5.0f; own scripts %6.0f",
            ms(e.self), e.name, ms(e.lua), ms(e.compile), ms(e.sv), ms(e.scripts), ms(e.self - e.lua - e.scripts), e.files,
            ms(e.toc), ms(e.exists), ms(e.own));
    }
    if (g_h && g_h->used) {
        int ht[TOP];
        int hn = g_h->top(ht, TOP);
        LOG("loadtime: slowest script handlers (file:line where the function starts; time, runs):");
        for (int i = 0; i < hn; i++)
            LOG("loadtime:   %7.0f ms %6u  %s", ms(g_h->h[ht[i]].ticks), g_h->h[ht[i]].calls, g_h->h[ht[i]].key);
    }
    LOG("loadtime: slowest files:");
    for (int i = 0; i < g_t.nslow; i++)
        LOG("loadtime:   %7.0f ms (compile %5.0f)  %s", ms(g_t.slow[i].ticks), ms(g_t.slow[i].compile),
            g_t.slow[i].path);
    long drawn = 0, skipped = 0;
    loadBarTake(&drawn, &skipped);
    if (drawn || skipped) LOG("loadtime: loading screen redraws: %ld drawn, %ld skipped (loadbar)", drawn, skipped);
    long hits = 0, stored = 0, refused = 0;
    luaCacheTake(&hits, &stored, &refused);
    if (hits || stored || refused)
        LOG("loadtime: compiled Lua cache: %ld files from cache, %ld compiled and stored, %ld refused (luacache)", hits,
            stored, refused);
    if (g_t.dropped) LOG("loadtime: %u addons not tallied (table full)", g_t.dropped);
}

// The last session's slowest script functions (scripttime).
void logScriptTime(const char *when) {
    if (!g_st || !g_st->used || !g_st->calls) return;
    int top[TOP];
    int n = g_st->top(top, TOP);
    LOG("scripttime: %s: scripts ran %.1f s in %u runs; slowest functions (exclusive ms, runs, slowest run ms, addon):",
        when, ms(g_st->total) / 1000.0, g_st->calls);
    for (int i = 0; i < n; i++) {
        const scripttime::Entry &x = g_st->e[top[i]];
        LOG("scripttime:   %8.0f %9u  max %6.1f  %-20s %s", ms(x.self), x.calls, ms(x.max),
            x.owner >= 0 ? g_st->o[x.owner].name : "?", x.key);
    }
    if (g_st->dropped) LOG("scripttime: %u runs not tallied (table full)", g_st->dropped);
}

// --- Lua API (0.9.56) ----------------------------------------------------------------

int __fastcall luaScriptTiming(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::type(L, 1) != lua::TNIL && g_sw_scripttime.installed) {
        bool on = lua::argOn(L, 1);
        if (on != g_sw_scripttime.on) LOG("scripttime: %s (DucielPerf_ScriptTiming)", on ? "on" : "off");
        g_sw_scripttime.on = on;
    }
    if (g_sw_scripttime.active()) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

using lua::setField;

int __fastcall luaGetScriptStats(lua_State L) {
    if (!g_st) return 0;
    const bool tt = lua::type(L, 1) == lua::TTABLE, ct = lua::type(L, 2) == lua::TTABLE,
               mt = lua::type(L, 3) == lua::TTABLE, ot = lua::type(L, 4) == lua::TTABLE;
    for (int i = 0; i < g_st->used; i++) {
        const scripttime::Entry &x = g_st->e[i];
        if (tt) setField(L, 1, x.key, ms(x.self));
        if (ct) setField(L, 2, x.key, (double)x.calls);
        if (mt) setField(L, 3, x.key, ms(x.max));
        if (ot && x.owner >= 0) {
            lua::pushstring(L, x.key);
            lua::pushstring(L, g_st->o[x.owner].name);
            lua::settable(L, 4);
        }
    }
    lua::pushnumber(L, g_st->used);
    lua::pushnumber(L, ms(g_st->total));
    lua::pushnumber(L, g_st->calls);
    return 3;
}

int __fastcall luaGetScriptOwners(lua_State L) {
    if (!g_st) return 0;
    const bool tt = lua::type(L, 1) == lua::TTABLE, ct = lua::type(L, 2) == lua::TTABLE;
    for (int i = 0; i < g_st->nowners; i++) {
        if (tt) setField(L, 1, g_st->o[i].name, ms(g_st->o[i].self));
        if (ct) setField(L, 2, g_st->o[i].name, (double)g_st->o[i].calls);
    }
    lua::pushnumber(L, g_st->nowners);
    return 1;
}

int __fastcall luaGetScriptWorst(lua_State L) {
    if (!g_st) return 0;
    int64_t t;
    int w = g_st->takeWorst(&t);
    if (w < 0) return 0;
    const scripttime::Entry &x = g_st->e[w];
    lua::pushnumber(L, ms(t));
    lua::pushstring(L, x.key);
    lua::pushstring(L, x.owner >= 0 ? g_st->o[x.owner].name : "?");
    return 3;
}

int __fastcall luaResetScriptStats(lua_State L) {
    if (g_st) g_st->reset();
    return 0;
}

} // namespace

bool scriptFrameTiming(bool on) {
    if (!g_st || !g_sw_scripttime.active()) return false;
    if (on && !g_st->frameOn) g_st->frameClear();
    g_st->frameOn = on;
    return true;
}

double scriptFrameTop(ScriptFrameFn *out, int *n) {
    if (!g_st || !g_st->frameOn) return *n = 0, 0.0;
    int idx[32];
    int k = g_st->frameTop(idx, *n < 32 ? *n : 32);
    for (int i = 0; i < k; i++) {
        const scripttime::Entry &x = g_st->e[idx[i]];
        out[i] = {x.key, x.owner >= 0 ? g_st->o[x.owner].name : "?", ms(g_st->fself[idx[i]]), g_st->fcalls[idx[i]]};
    }
    *n = k;
    return ms(g_st->ftotal);
}

void scriptFrameOwners(int64_t *ticks, int cap) {
    if (g_st && g_st->frameOn && cap >= g_st->nowners) g_st->frameOwners(ticks);
}

void scriptFrameClear() {
    if (g_st) g_st->frameClear();
}

int scriptOwners(const char **names, int64_t *ticks, uint32_t *calls, int cap) {
    if (!g_st) return 0;
    int n = g_st->nowners < cap ? g_st->nowners : cap;
    for (int i = 0; i < n; i++) names[i] = g_st->o[i].name, ticks[i] = g_st->o[i].self, calls[i] = g_st->o[i].calls;
    return n;
}

void registerScriptTimeLua() {
    if (!g_sw_scripttime.installed) return;
    lua::registerFunction("DucielPerf_ScriptTiming", &luaScriptTiming);
    lua::registerFunction("DucielPerf_GetScriptStats", &luaGetScriptStats);
    lua::registerFunction("DucielPerf_GetScriptOwners", &luaGetScriptOwners);
    lua::registerFunction("DucielPerf_GetScriptWorst", &luaGetScriptWorst);
    lua::registerFunction("DucielPerf_ResetScriptStats", &luaResetScriptStats);
}

void loadTimeBegin() {
    if (g_st) {
        logScriptTime("last session");
        g_st->clear(); // the old Lua state's functions are gone
    }
    if (!g_installed) return;
    g_t.clear();
    if (g_h) g_h->clear();
    g_xml_compile = 0;
    g_in_file = 0;
    g_in_script = 0;
    g_tid = timing::threadId();
    g_start = now();
    g_window = true;
}

void loadTimeOnSceneEnd() {
    if (!g_window || timing::threadId() != g_tid || !wow::isInGame()) return;
    g_window = false;
    report();
}

bool installLoadTime() {
    // One luaL_loadbuffer hook for the UI load timer and the compiled Lua cache (0.9.53).
    const bool time = config_int("loadtime", 1) != 0, cache = luaCacheConfigured();
    if (!time) LOG("perf: UI load timing off (loadtime=0 in ducielperf.cfg)");
    if (!cache) LOG("perf: compiled Lua cache off (luacache=0 in ducielperf.cfg)");
    if (!time && !cache) return false;
    if (memcmp((const void *)ADDR_LOADBUFFER, k_loadbuffer, sizeof k_loadbuffer) != 0) {
        LOG("perf: luaL_loadbuffer 0x6F5690 has unexpected bytes (another DLL?): no UI load timing, no Lua cache");
        return false;
    }
    if (!hook(ADDR_LOADBUFFER, &loadBufferDetour, &o_loadbuffer, "luaL_loadbuffer")) return false;
    luaCacheInstalled();
    if (!time) return true;
    bool a = memcmp((const void *)ADDR_ADDON, k_addon, sizeof k_addon) == 0;
    bool f = memcmp((const void *)ADDR_FILE, k_file, sizeof k_file) == 0;
    bool s = memcmp((const void *)ADDR_SCRIPT, k_script, sizeof k_script) == 0;
    if (!a || !f || !s) {
        LOG("perf: UI load timing: unexpected bytes at%s%s%s (another DLL?), not hooked", a ? "" : " 0x51F240",
            f ? "" : " 0x704BC0", s ? "" : " 0x702710");
        return true;
    }
    // 0.9.51: optional finer split (left out if another DLL changed them).
    bool tc = memcmp((const void *)ADDR_TOC, k_toc, sizeof k_toc) == 0;
    // 1.2: the file check is detoured by ClassicAPI, nampower 5 and UnitXP v94: timed through them.
    const prologue::State exs = prologue::checkClient(ADDR_EXISTS, k_exists, sizeof k_exists);
    bool ex = exs != prologue::CHANGED;
    if (exs == prologue::OTHER_DLL) {
        char d[MAX_PATH + 32];
        LOG("perf: UI load timing: file check 0x648A30 already detoured by another DLL (jump to %s), timed through it",
            prologue::describe(prologue::jmpTarget((const uint8_t *)ADDR_EXISTS, ADDR_EXISTS), d, sizeof d));
    }
    if (!tc || !ex) LOG("perf: UI load timing: no%s%s split (unexpected bytes)", tc ? "" : " TOC loader", ex ? "" : " file check");
    g_t.e = (loadtime::Entry *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(loadtime::Entry) * loadtime::SLOTS);
    if (!g_t.e) return true;
    g_h = (loadtime::Handlers *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(loadtime::Handlers));
    g_installed = hook(ADDR_ADDON, &addonDetour, &o_addon, "AddOn_Load") &&
                  hook(ADDR_FILE, &fileDetour, &o_file, "FrameScript_ExecuteFile") &&
                  hook(ADDR_SCRIPT, &scriptDetour, &o_script, "FrameScript_Run");
    if (g_installed && tc) hook(ADDR_TOC, &tocDetour, &o_toc, "AddOn_LoadTocFiles");
    // 0.9.66: scripts without arguments (events without arguments, ...), left out if changed.
    if (g_installed) {
        if (memcmp((const void *)ADDR_SCRIPT0, k_script, sizeof k_script) == 0)
            hook(ADDR_SCRIPT0, &script0Detour, &o_script0, "FrameScript_Run0");
        else
            LOG("perf: script time: unexpected bytes at 0x702690 (another DLL?): scripts without arguments not timed");
    }
    if (g_installed && ex) hook(ADDR_EXISTS, &existsDetour, &o_exists, "SFile_Exists");
    // 0.9.56: script handler time in play, through the same script runner hook.
    if (g_installed) g_st = (scripttime::State *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(scripttime::State));
    if (g_st) g_st->clear();
    g_sw_scripttime.installed = g_st != nullptr;
    g_sw_scripttime.on = g_sw_scripttime.installed && config_int("scripttime", 0) != 0;
    if (g_sw_scripttime.on) LOG("perf: script handler time in play on (scripttime=1)");
    return true;
}

} // namespace perf
