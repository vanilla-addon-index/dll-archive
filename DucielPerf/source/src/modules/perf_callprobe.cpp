// Lua call path probe (docs/luavm-callpath.md): where a Lua call's time goes
// in game. The luavm benchmark showed call-bound code 5-8x slower in game than on the host
// with the same interpreter (fib(24) 36 ms vs 4.3 ms), while loop-bound code ran at host speed.
//
// DucielPerf_CallProbe() (or callprobe=<seconds> in ducielperf.cfg: once, that many seconds
// after the first in-game frame; callprobe_exit=1 then ends the process) writes to
// Logs\ducielperf.log:
//   1. the running lua_State's hook fields (hookmask +0x30, allowhook +0x31, basehookcount
//      +0x34, hook +0x3C) and who patched the entry of each call-path function (jmp chains
//      followed through trampolines and stubs);
//   2. per kind of call, the time per call (loop time minus the empty loop's), best of 3,
//      with the client's interpreter and, when installed, luavm;
//   3. per kind of call, a modsample profile of a ~2 s loop (Logs\ducielperf_reports.log,
//      label "callprobe: <kind>"), client interpreter.
// Diagnostics only: nothing is changed while it is not running.
// Investigation tool: compiled only in diag builds (./build.sh diag, DP_DIAG); the
// header gives empty stand-ins otherwise.
#ifdef DP_DIAG
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "perf.h"

namespace perf {

const char *moduleSampleStart(double secs, const char *label);
const char *moduleSampleResult(); // hookmap.cpp

namespace {

const char k_probe_lua[] = R"LUA(
local function f() end
local function g(x) return x end
local rawequal, GetTime, nop = rawequal, GetTime, DucielPerf_CallProbeNop
local frame = UIParent
local isShown = frame and frame.IsShown
DucielPerf_CallProbeList = {
  { "empty loop", function(n) for i = 1, n do end end },
  { "Lua call f()", function(n) for i = 1, n do f() end end },
  { "Lua call g(i) -> i", function(n) local s = 0 for i = 1, n do s = g(i) end return s end },
  { "C rawequal(i, i) (WoW.exe lib)", function(n) for i = 1, n do rawequal(i, i) end end },
  { "C GetTime() (WoW.exe API)", function(n) for i = 1, n do GetTime() end end },
  { "C DucielPerf nop (DLL)", function(n) for i = 1, n do nop() end end },
  { "frame:IsShown() (method)", frame and function(n) for i = 1, n do frame:IsShown() end end or nil },
  { "IsShown(frame) (no lookup)", isShown and function(n) for i = 1, n do isShown(frame) end end or nil },
}
)LUA";

constexpr int N_CASES = 8;
const int k_sampled[] = {1, 3, 4, 5, 6}; // profiled with modsample

int __fastcall luaNop(lua_State) { return 0; }

double qpcMs() {
    static double per;
    LARGE_INTEGER c;
    if (per == 0) {
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        per = 1000.0 / (double)fq.QuadPart;
    }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * per;
}

void modName(uint32_t a, char *out, size_t cap) {
    HMODULE m = nullptr;
    char path[MAX_PATH];
    if (a && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                (LPCSTR)(uintptr_t)a, &m) &&
        GetModuleFileNameA(m, path, sizeof path)) {
        const char *b = strrchr(path, '\\');
        snprintf(out, cap, "%s+0x%X", b ? b + 1 : path, a - (uint32_t)(uintptr_t)m);
    } else {
        snprintf(out, cap, "0x%08X", a);
    }
}

bool readable(uint32_t a, uint32_t n) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((const void *)(uintptr_t)a, &mi, sizeof mi) || mi.State != MEM_COMMIT) return false;
    if (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    return a + n <= (uint32_t)(uintptr_t)mi.BaseAddress + (uint32_t)mi.RegionSize;
}

// "E9 rel32" / "FF 25 [abs]" / "68 imm32 C3" jumps from a, up to 6 hops.
void logEntry(uint32_t a, const char *name) {
    char line[512];
    size_t l = (size_t)snprintf(line, sizeof line, "callprobe: %-22s 0x%06X", name, a);
    uint32_t p = a;
    for (int hop = 0; hop < 6 && readable(p, 8); hop++) {
        const uint8_t *b = (const uint8_t *)(uintptr_t)p;
        uint32_t next = 0;
        if (b[0] == 0xE9) next = p + 5 + *(const int32_t *)(b + 1);
        else if (b[0] == 0xFF && b[1] == 0x25 && readable(*(const uint32_t *)(b + 2), 4))
            next = **(const uint32_t *const *)(b + 2);
        else if (b[0] == 0x68 && b[5] == 0xC3) next = *(const uint32_t *)(b + 1);
        if (!next) break;
        char m[96];
        modName(next, m, sizeof m);
        l += (size_t)snprintf(line + l, sizeof line - l, " -> %s", m);
        if (l >= sizeof line - 100) break;
        p = next;
    }
    if (p == a && readable(a, 8)) {
        const uint8_t *b = (const uint8_t *)(uintptr_t)a;
        snprintf(line + l, sizeof line - l, "  (not patched: %02X %02X %02X %02X %02X)", b[0], b[1], b[2], b[3], b[4]);
    }
    LOG("%s", line);
}

struct Entry {
    uint32_t a;
    const char *name;
};
const Entry k_entries[] = {
    {0x6F6050, "luaD_precall"},       {0x6F6470, "luaD_poscall"},     {0x6F65A0, "luaD_call"},
    {0x6F8720, "luaV_execute"},       {0x6F5F80, "luaD_callhook"},    {0x42A320, "Lua protection check"},
    {0x6F9F60, "luaF_close"},         {0x6F7F40, "luaV_settable"},    {0x6F7BD0, "luaT_gettmbyobj"},
    {0x7020B0, "frame __index"},      {0x702000, "class method lookup"}, {0x6F9D00, "luaS_newlstr"},
    {0x6F7340, "luaC_collectgarbage"}, {0x6F3810, "lua_pushnumber"},  {0x6F39F0, "lua_pushboolean"},
};

void logHookState(lua_State L) {
    uint32_t s = (uint32_t)(uintptr_t)L;
    uint8_t mask = *(volatile uint8_t *)(uintptr_t)(s + 0x30), allow = *(volatile uint8_t *)(uintptr_t)(s + 0x31);
    uint32_t base = *(volatile uint32_t *)(uintptr_t)(s + 0x34), hookfn = *(volatile uint32_t *)(uintptr_t)(s + 0x3C);
    char m[96];
    modName(hookfn, m, sizeof m);
    LOG("callprobe: lua_State 0x%08X: hookmask 0x%02X (call %d, return %d, line %d, count %d), allowhook %u, "
        "basehookcount %u, hook %s",
        s, mask, mask & 1, (mask >> 1) & 1, (mask >> 2) & 1, (mask >> 3) & 1, allow, base, hookfn ? m : "none");
    // The CVar behind the hook, as the login warning in DucielPerf.lua reads it.
    int top = lua::gettop(L);
    lua::getglobal(L, "GetCVar");
    lua::pushstring(L, "scriptProfile");
    if (lua::type(L, -2) == lua::TFUNCTION && lua::pcall(L, 1, 1, 0) == 0)
        LOG("callprobe: GetCVar(\"scriptProfile\") = %s", lua::isstring(L, -1) ? lua::tostring(L, -1) : "(not a string)");
    else
        LOG("callprobe: GetCVar(\"scriptProfile\") failed: %s", lua::isstring(L, -1) ? lua::tostring(L, -1) : "?");
    lua::settop(L, top);
    for (const Entry &e : k_entries) logEntry(e.a, e.name);
}

// Calls case i's function with n; ms, or < 0 on error.
double runCase(lua_State L, int list, int i, double n) {
    lua::pushnumber(L, i);
    lua::gettable(L, list);
    if (lua::type(L, -1) != lua::TTABLE) {
        lua::pop(L, 1);
        return -1;
    }
    lua::pushnumber(L, 2);
    lua::gettable(L, -2);
    if (lua::type(L, -1) != lua::TFUNCTION) {
        lua::pop(L, 2);
        return -1;
    }
    lua::pushnumber(L, n);
    double t0 = qpcMs();
    int st = lua::pcall(L, 1, 0, 0);
    double t = qpcMs() - t0;
    if (st) {
        LOG("callprobe: case %d: error %s", i, lua::isstring(L, -1) ? lua::tostring(L, -1) : "?");
        lua::pop(L, 2);
        return -1;
    }
    lua::pop(L, 1);
    return t;
}

const char *caseName(lua_State L, int list, int i, char *out, size_t cap) {
    lua::pushnumber(L, i);
    lua::gettable(L, list);
    lua::pushnumber(L, 1);
    lua::gettable(L, -2);
    snprintf(out, cap, "%s", lua::isstring(L, -1) ? lua::tostring(L, -1) : "?");
    lua::pop(L, 2);
    return out;
}

// Iterations for about ms milliseconds of case i.
double calibrate(lua_State L, int list, int i, double ms) {
    double n = 20000;
    for (int k = 0; k < 8; k++) {
        double t = runCase(L, list, i, n);
        if (t < 0) return -1;
        if (t > ms / 8) return n * ms / t;
        n *= 4;
    }
    return n;
}

bool g_running;

void probe(lua_State L, bool sample) {
    if (g_running) return;
    g_running = true;
    int top = lua::gettop(L);
    LOG("callprobe: start (%s)", sample ? "timings and profiles" : "timings");
    logHookState(L);
    typedef int(__fastcall * LoadBufferFn)(lua_State, const char *, uint32_t, const char *);
    if (fn<LoadBufferFn>(0x6F5690)(L, k_probe_lua, (uint32_t)strlen(k_probe_lua), "=DucielPerf_CallProbe") ||
        lua::pcall(L, 0, 0, 0)) {
        LOG("callprobe: chunk did not load: %s", lua::isstring(L, -1) ? lua::tostring(L, -1) : "?");
        lua::settop(L, top);
        g_running = false;
        return;
    }
    lua::getglobal(L, "DucielPerf_CallProbeList");
    int list = lua::gettop(L);
    bool vm0 = g_sw_luavm.on;
    int modes = g_sw_luavm.installed && luaVmHold(true) ? 2 : 1; // both detours in while modes change
    double base[2] = {0, 0};
    LOG("callprobe: ns per iteration, best of 3 (minus the empty loop: ns per call)%s",
        modes == 2 ? "; client interpreter | luavm" : "");
    for (int i = 1; i <= N_CASES; i++) {
        char name[64];
        caseName(L, list, i, name, sizeof name);
        double ns[2] = {-1, -1};
        for (int m = 0; m < modes; m++) {
            g_sw_luavm.on = m == 1;
            double n = calibrate(L, list, i, 250);
            double best = 1e30;
            for (int r = 0; r < 3 && n > 0; r++) {
                double t = runCase(L, list, i, n);
                if (t >= 0 && t < best) best = t;
            }
            if (n > 0 && best < 1e30) ns[m] = best * 1e6 / n;
        }
        g_sw_luavm.on = vm0;
        if (i == 1) base[0] = ns[0], base[1] = ns[1];
        if (ns[0] < 0) {
            LOG("callprobe:   %-32s (not run)", name);
        } else if (modes == 2) {
            LOG("callprobe:   %-32s %7.1f ns (%6.1f per call) | %7.1f ns (%6.1f per call)", name, ns[0],
                i == 1 ? 0 : ns[0] - base[0], ns[1], i == 1 ? 0 : ns[1] - base[1]);
        } else {
            LOG("callprobe:   %-32s %7.1f ns (%6.1f per call)", name, ns[0], i == 1 ? 0 : ns[0] - base[0]);
        }
    }
    if (sample) {
        g_sw_luavm.on = false;
        for (int i : k_sampled) {
            char name[64], label[96];
            caseName(L, list, i, name, sizeof name);
            snprintf(label, sizeof label, "callprobe: %s", name);
            double n = calibrate(L, list, i, 2600); // the sampler runs 2 s inside it
            if (n <= 0) continue;
            if (const char *why = moduleSampleStart(2, label)) {
                LOG("callprobe: no profile for %s: %s", name, why);
                continue;
            }
            runCase(L, list, i, n);
            for (int w = 0; w < 400 && !moduleSampleResult(); w++) Sleep(10); // the report is written
        }
        g_sw_luavm.on = vm0;
    }
    if (modes == 2) luaVmHold(false);
    lua::settop(L, top);
    LOG("callprobe: done");
    g_running = false;
}

int __fastcall luaProbe(lua_State L) {
    bool sample = lua::gettop(L) < 1 || lua::type(L, 1) == lua::TNIL || lua::argOn(L, 1);
    probe(L, sample);
    lua::settop(L, 0);
    lua::pushstring(L, "callprobe: see Logs\\ducielperf.log (and ducielperf_reports.log for the profiles)");
    return 1;
}

int g_auto_s = -1, g_auto_exit;
int64_t g_ingame_since;
bool g_auto_done;

} // namespace

bool callProbePending() {
    if (g_auto_s < 0) {
        g_auto_s = config_int("callprobe", 0);
        g_auto_exit = config_int("callprobe_exit", 0);
    }
    return g_auto_s > 0 && !g_auto_done;
}

void callProbeOnSceneEnd() {
    if (!callProbePending()) return;
    if (!wow::isInGame()) {
        g_ingame_since = 0;
        return;
    }
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    if (!g_ingame_since) {
        g_ingame_since = c.QuadPart;
        return;
    }
    if (c.QuadPart - g_ingame_since < (int64_t)g_auto_s * f.QuadPart) return;
    g_auto_done = true;
    lua_State L = lua::getContext();
    if (!L) return;
    probe(L, true);
    // The luavm benchmark (docs/luavm.md section 9) in the same session, when installed.
    int top = lua::gettop(L);
    lua::getglobal(L, "DucielPerf_LuaVmBench");
    if (lua::type(L, -1) == lua::TFUNCTION) {
        lua::pushnumber(L, 3);
        if (lua::pcall(L, 1, 1, 0) == 0 && lua::isstring(L, -1)) LOG("callprobe: luavm bench:\n%s", lua::tostring(L, -1));
    }
    lua::settop(L, top);
    if (g_auto_exit) {
        LOG("callprobe: ending the game process (callprobe_exit=1)");
        log_close();
        TerminateProcess(GetCurrentProcess(), 0);
    }
}

void registerCallProbeLua() {
    lua::registerFunction("DucielPerf_CallProbe", &luaProbe);
    lua::registerFunction("DucielPerf_CallProbeNop", &luaNop);
}

} // namespace perf

#endif // DP_DIAG
