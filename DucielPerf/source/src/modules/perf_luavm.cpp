// Lua VM rewrite (docs/luavm.md, horizons 4.2): the client's interpreter and table
// lookups, rebuilt from its disassembly (luavm_core.h) with modern code generation.
//
//   luavm    luaV_execute (0x6F8720) replaced: computed-goto dispatch, pc / base / k in
//            registers, the table lookups and the number cases of ==, <, <= inline.
//            Every helper (settable, metamethods, calls, GC, errors, hooks) is the
//            client's own, called at its address, so other DLLs' hooks on them
//            (ClassicAPI: luaV_settable, luaT_gettmbyobj...) still run.
//   luahget  the client's luaH_getnum / luaH_getstr / luaH_get (0x6FA700 / 0x6FA760 /
//            0x6FA7A0) replaced by the same inline lookups, for everything else that
//            looks up tables (the C API, the client's gettable / settable).
//
// Both off by default (cfg 0: available, off; 1: on; -1: not available), switchable live.
// 1.0: a switch's detours are in place only while it is on (or while the benchmark runs):
// off, the client's functions run untouched, with no jump per table lookup (luaH_* run
// millions of times a second in a raid UI). Switching on puts them in (one thread freeze),
// switching off takes them out again.
// A switch only changes new entries into the VM (from C: an event, a pcall, a
// metamethod); a run already in progress finishes in the VM it started in, which is
// safe because both keep the same CallInfo protocol.
//
// Available only if every function replaced or inlined still holds the client's bytes
// (hashes below, taken from WoW.exe 1.12.1 build 5875): another DLL's hook on one of
// them would be bypassed. Checked again before the detours go in and at every new Lua
// state (login, /reload): a DLL that hooks one of them later switches both off.
//
// Lua:
//   DucielPerf_LuaVm([on]) -> on                (luavm)
//   DucielPerf_LuaHGet([on]) -> on              (luahget)
//   DucielPerf_LuaVmBench([reps]) -> text       the benchmark of luavm_bench.h with both
//                                               off, luahget on, both on; per entry ms and
//                                               ratio, checksums compared; also logged
//   DucielPerf_GetLuaVmStats([t]) -> t          installed / on, entries into the new VM
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "luavm_bench.h"
#include "luavm_core.h"
#include "perf.h"

namespace perf {

Switch g_sw_luavm, g_sw_luahget;

namespace {

using luavm::LClosure;
using luavm::LState;
using luavm::Table;
using luavm::TObj;
using luavm::TString;
using luavm::UpVal;

// --- The client's helpers (all __fastcall: ECX, EDX, then the stack, callee pops) -------
struct ClientP {
    static const TObj *nilObject() { return (const TObj *)0x811BC0; } // luaO_nilobject
    static uint32_t *cur() { return (uint32_t *)0xCEEAC0; }            // taint owner
    static const uint32_t *on() { return (const uint32_t *)0xCEEAC4; } // tainting on
    // luaC_checkGC: global_State nblocks (+0x28) >= GCthreshold (+0x24)
    static bool gcDue(LState *L) { return *(const uint32_t *)(L->G + 0x28) >= *(const uint32_t *)(L->G + 0x24); }
    static void collect(LState *L) { fn<void(__fastcall *)(LState *)>(0x6F7340)(L); }
    static const TObj *index(LState *L, const TObj *t, TObj *key, int loop) {
        return fn<const TObj *(__fastcall *)(LState *, const TObj *, TObj *, int)>(0x6F7D60)(L, t, key, loop);
    }
    static const TObj *getnotable(LState *L, const TObj *t, TObj *key, int loop) {
        return fn<const TObj *(__fastcall *)(LState *, const TObj *, TObj *, int)>(0x6F7EE0)(L, t, key, loop);
    }
    static void settable(LState *L, const TObj *t, TObj *key, TObj *val) {
        fn<void(__fastcall *)(LState *, const TObj *, TObj *, TObj *)>(0x6F7F40)(L, t, key, val);
    }
    static void arith(LState *L, TObj *ra, const TObj *rb, const TObj *rc, int op) {
        fn<void(__fastcall *)(LState *, TObj *, const TObj *, const TObj *, int)>(0x6F9A80)(L, ra, rb, rc, op);
    }
    static const TObj *tonumber(const TObj *obj, TObj *n) {
        return fn<const TObj *(__fastcall *)(const TObj *, TObj *)>(0x6F7C20)(obj, n);
    }
    static int callBinTM(LState *L, const TObj *p1, const TObj *p2, TObj *res, int event) {
        return fn<int(__fastcall *)(LState *, const TObj *, const TObj *, TObj *, int)>(0x6F8670)(L, p1, p2, res,
                                                                                                 event);
    }
    static void arithError(LState *L, const TObj *p1, const TObj *p2) {
        fn<void(__fastcall *)(LState *, const TObj *, const TObj *)>(0x6FC6F0)(L, p1, p2);
    }
    static void concat(LState *L, int total, int last) { fn<void(__fastcall *)(LState *, int, int)>(0x6F84D0)(L, total, last); }
    static int equalval(LState *L, const TObj *a, const TObj *b) {
        return fn<int(__fastcall *)(LState *, const TObj *, const TObj *)>(0x6F8330)(L, a, b);
    }
    static int lessthan(LState *L, const TObj *a, const TObj *b) {
        return fn<int(__fastcall *)(LState *, const TObj *, const TObj *)>(0x6F8190)(L, a, b);
    }
    static int lessequal(LState *L, const TObj *a, const TObj *b) {
        return fn<int(__fastcall *)(LState *, const TObj *, const TObj *)>(0x6F99E0)(L, a, b);
    }
    static TObj *precall(LState *L, TObj *func) { return fn<TObj *(__fastcall *)(LState *, TObj *)>(0x6F6050)(L, func); }
    static void poscall(LState *L, int wanted, TObj *first) {
        fn<void(__fastcall *)(LState *, int, TObj *)>(0x6F6470)(L, wanted, first);
    }
    static void call(LState *L, TObj *func, int nresults) {
        fn<void(__fastcall *)(LState *, TObj *, int)>(0x6F65A0)(L, func, nresults);
    }
    static void callhook(LState *L, int event, int line) {
        fn<void(__fastcall *)(LState *, int, int)>(0x6F5F80)(L, event, line);
    }
    static void traceexec(LState *L) { fn<void(__fastcall *)(LState *)>(0x6F9900)(L); }
    static const TString *newlstr(LState *L, const char *s, size_t l) {
        return fn<const TString *(__fastcall *)(LState *, const char *, size_t)>(0x6F9D00)(L, s, l);
    }
    static Table *newtable(LState *L, int narray, int lnhash) {
        return fn<Table *(__fastcall *)(LState *, int, int)>(0x6FA4F0)(L, narray, lnhash);
    }
    static TObj *setnum(LState *L, Table *t, int key) {
        return fn<TObj *(__fastcall *)(LState *, Table *, int)>(0x6FAD80)(L, t, key);
    }
    static LClosure *newLclosure(LState *L, int nup, TObj *e) {
        return fn<LClosure *(__fastcall *)(LState *, int, TObj *)>(0x6F9EB0)(L, nup, e);
    }
    static UpVal *findupval(LState *L, TObj *level) { return fn<UpVal *(__fastcall *)(LState *, TObj *)>(0x6F9F10)(L, level); }
    static void close(LState *L, TObj *level) { fn<void(__fastcall *)(LState *, TObj *)>(0x6F9F60)(L, level); }
    // luaG_runerror (0x6FC870, cdecl) with the client's own messages (0x8719F4 / D4 / B8).
    static void forError(LState *L, int which) {
        static const uintptr_t msg[3] = {0x8719F4, 0x8719D4, 0x8719B8};
        fn<void(__cdecl *)(LState *, const char *, ...)>(0x6FC870)(L, (const char *)msg[which]);
    }
};

// --- Integrity: the functions replaced or inlined, as WoW.exe 1.12.1 (5875) has them -----
struct Code {
    const char *name;
    uintptr_t at;
    uint32_t size;
    uint64_t tail; // FNV-1a 64 of bytes 5.. (after a 5-byte detour)
    uint64_t full; // of all bytes
    int hooked;    // 1: luavm detours it, 2: luahget does
};
const Code k_code[] = {
    {"luaV_execute", 0x6F8720, 0x11E0, 0xF24021E1239A5FDCull, 0xBBC1DB7C3ED5D233ull, 1},
    {"luaH_getnum", 0x6FA700, 0x60, 0xBDCC56130392DF8Dull, 0x3CE920288BC84C42ull, 2},
    {"luaH_getstr", 0x6FA760, 0x40, 0xEAF052FB2CC28F8Bull, 0x1742EAE00D2C8493ull, 2},
    {"luaH_get", 0x6FA7A0, 0x60, 0x31C4CA100CBEEDE4ull, 0xB5014AC877F39EEFull, 2},
    {"generic lookup", 0x6FA800, 0x40, 0xFBE03741E7AE11E8ull, 0xD2534D6640F34587ull, 0},
    {"luaO_rawequalObj", 0x6F58B0, 0x50, 0xFEE7AC9AE491ABFEull, 0x2C097046877FD6DDull, 0},
    {"luaH_mainposition", 0x6FA1A0, 0xC0, 0x1100958C827A168Eull, 0xCC43004D7B630A9Cull, 0},
    {"hashnum", 0x6FA260, 0x40, 0x582AF0D60DFD1757ull, 0x2CE47DB6E47A9D03ull, 0},
    {"luaV_equalval", 0x6F8330, 0x110, 0x8810EEA723D23024ull, 0x541710C78ADD055Dull, 0},
    {"luaV_lessthan", 0x6F8190, 0x80, 0xF829DC8FA74DE19Aull, 0x24E4CF74C292D667ull, 0},
    {"luaV_lessequal", 0x6F99E0, 0xA0, 0x44597229A567A302ull, 0x70F75AA62B641633ull, 0},
};
constexpr int N_CODE = sizeof k_code / sizeof k_code[0];

uint64_t fnv(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

// Which bytes differ from WoW.exe on disk (up to 6 runs), for the log.
void logDiff(const Code &c) {
    char path[MAX_PATH];
    if (!GetModuleFileNameA(nullptr, path, sizeof path)) return;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    uint8_t hdr[4096];
    DWORD got = 0;
    ReadFile(f, hdr, sizeof hdr, &got, nullptr);
    uint32_t pe = got >= 0x40 ? *(uint32_t *)(hdr + 0x3C) : 0;
    if (pe + 0x200 > got) {
        CloseHandle(f);
        return;
    }
    uint16_t ns = *(uint16_t *)(hdr + pe + 6), osz = *(uint16_t *)(hdr + pe + 20);
    uint32_t base = *(uint32_t *)(hdr + pe + 24 + 28), rva = (uint32_t)c.at - base, off = 0;
    for (int i = 0; i < ns; i++) {
        const uint8_t *s = hdr + pe + 24 + osz + 40 * i;
        uint32_t vs = *(uint32_t *)(s + 8), va = *(uint32_t *)(s + 12), rp = *(uint32_t *)(s + 20);
        if (rva >= va && rva < va + vs) off = rva - va + rp;
    }
    static uint8_t disk[0x1200];
    if (!off || c.size > sizeof disk || SetFilePointer(f, (LONG)off, nullptr, FILE_BEGIN) == INVALID_SET_FILE_POINTER ||
        !ReadFile(f, disk, c.size, &got, nullptr) || got != c.size) {
        CloseHandle(f);
        LOG("luavm:   (could not read %s to compare)", path);
        return;
    }
    CloseHandle(f);
    const uint8_t *live = (const uint8_t *)c.at;
    int runs = 0;
    for (uint32_t i = 0; i < c.size && runs < 6;) {
        if (live[i] == disk[i]) {
            i++;
            continue;
        }
        uint32_t e = i;
        while (e < c.size && live[e] != disk[e] && e - i < 16) e++;
        char a[64], b[64];
        size_t al = 0, bl = 0;
        for (uint32_t k = i; k < e; k++) {
            al += (size_t)snprintf(a + al, sizeof a - al, "%02X", disk[k]);
            bl += (size_t)snprintf(b + bl, sizeof b - bl, "%02X", live[k]);
        }
        LOG("luavm:   0x%X: WoW.exe %s, in memory %s", (unsigned)(c.at + i), a, b);
        runs++;
        i = e;
    }
    if (!runs) LOG("luavm:   same bytes as %s (this DLL's hashes are wrong)", path);
}

// Our detours are (or may be) in place: luaV_execute, the three luaH_* lookups.
bool g_vm_hooked, g_hg_hooked;

// Every function holds the client's bytes; the ones we detour are checked after their
// first 5 bytes (our jump) while our detour is in place. Logs the first difference.
bool codeOk() {
    for (int i = 0; i < N_CODE; i++) {
        const Code &c = k_code[i];
        const uint8_t *p = (const uint8_t *)c.at;
        bool ours = (c.hooked == 1 && g_vm_hooked) || (c.hooked == 2 && g_hg_hooked);
        bool ok = ours ? fnv(p + 5, c.size - 5) == c.tail : fnv(p, c.size) == c.full;
        if (!ok) {
            LOG("luavm: %s (0x%X) is not the client's code (another DLL's patch, or another client build)", c.name,
                (unsigned)c.at);
            logDiff(c);
            return false;
        }
    }
    return true;
}

// --- Detours ---------------------------------------------------------------------------
typedef TObj *(__fastcall *ExecuteFn)(LState *L);
typedef const TObj *(__fastcall *GetNumFn)(const Table *t, int key);
typedef const TObj *(__fastcall *GetStrFn)(const Table *t, const TString *key);
typedef const TObj *(__fastcall *GetFn)(const Table *t, const TObj *key);
ExecuteFn o_execute;
GetNumFn o_getnum;
GetStrFn o_getstr;
GetFn o_get;
volatile LONG g_entries; // runs started in the new VM

TObj *__fastcall executeDetour(LState *L) {
    if (!g_sw_luavm.on) return o_execute(L);
    g_entries++;
    return luavm::execute<ClientP>(L);
}
const TObj *__fastcall getNumDetour(const Table *t, int key) {
    return g_sw_luahget.on ? luavm::getNum<ClientP>(t, key) : o_getnum(t, key);
}
const TObj *__fastcall getStrDetour(const Table *t, const TString *key) {
    return g_sw_luahget.on ? luavm::getStr<ClientP>(t, key) : o_getstr(t, key);
}
const TObj *__fastcall getDetour(const Table *t, const TObj *key) {
    return g_sw_luahget.on ? luavm::get<ClientP>(t, key) : o_get(t, key);
}

// --- Detours in place only while wanted (1.0) ------------------------------------------
bool g_hold; // the benchmark (or callprobe) switches modes between calls: both detours stay in

// Puts each switch's detours in or takes them out, to match on || g_hold. One thread freeze
// for all of them. Before putting any in, the functions must still be the client's.
bool syncHooks() {
    const bool vm = g_sw_luavm.installed && (g_sw_luavm.on || g_hold);
    const bool hg = g_sw_luahget.installed && (g_sw_luahget.on || g_hold);
    if (vm == g_vm_hooked && hg == g_hg_hooked) return true;
    if (((vm && !g_vm_hooked) || (hg && !g_hg_hooked)) && !codeOk()) return false;
    hooks_batch_begin();
    bool ok = true;
    if (vm != g_vm_hooked) ok &= hook_set_enabled(0x6F8720, (void *)&executeDetour, (void **)&o_execute, vm, "luaV_execute");
    if (hg != g_hg_hooked) {
        ok &= hook_set_enabled(0x6FA700, (void *)&getNumDetour, (void **)&o_getnum, hg, "luaH_getnum");
        ok &= hook_set_enabled(0x6FA760, (void *)&getStrDetour, (void **)&o_getstr, hg, "luaH_getstr");
        ok &= hook_set_enabled(0x6FA7A0, (void *)&getDetour, (void **)&o_get, hg, "luaH_get");
    }
    ok &= hooks_batch_end();
    // On a failure some of ours may be in: count them as in (codeOk then checks the tails,
    // which match either way). The detours forward to the client's code while switched off.
    g_vm_hooked = ok ? vm : (g_vm_hooked || vm);
    g_hg_hooked = ok ? hg : (g_hg_hooked || hg);
    if (!ok) LOG("luavm: the detours could not be %s", vm || hg ? "put in" : "taken out");
    return ok;
}

bool setSwitch(Switch &sw, bool on, const char *name) {
    if (!sw.installed) return !on; // off already; on needs a restart
    if (on == sw.on) return true;
    sw.on = on; // the detour (when in place) reads it at the next call
    if (!syncHooks() && on) {
        sw.on = false;
        syncHooks();
        LOG("luavm: %s stays off", name);
        return false;
    }
    LOG("luavm: %s %s", name, on ? "on" : "off");
    return true;
}

// --- Lua --------------------------------------------------------------------------------
int luaSwitch(lua_State L, Switch &sw, const char *name) {
    if (lua::type(L, 1) != lua::TNONE && lua::type(L, 1) != lua::TNIL) setSwitch(sw, lua::argOn(L, 1), name);
    if (sw.active()) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}
int __fastcall luaVm(lua_State L) { return luaSwitch(L, g_sw_luavm, "luavm"); }
int __fastcall luaHGet(lua_State L) { return luaSwitch(L, g_sw_luahget, "luahget"); }

double qpcMs() {
    static double per = 0;
    LARGE_INTEGER c;
    if (per == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        per = 1000.0 / (double)f.QuadPart;
    }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * per;
}

// DucielPerf_LuaVmBench([reps]): each benchmark function, called through lua_pcall (a new
// entry into the VM, so the switches apply), with both switches off (the client's code),
// luahget only, and both on; best of reps (default 3), modes alternating.
int __fastcall luaBench(lua_State L) {
    if (!g_sw_luavm.installed || !g_sw_luahget.installed) {
        lua::pushstring(L, "luavm / luahget not installed (see Logs\\ducielperf.log)");
        return 1;
    }
    int reps = lua::type(L, 1) == lua::TNUMBER ? (int)lua::tonumber(L, 1) : 3;
    if (reps < 1) reps = 1;
    if (reps > 20) reps = 20;
    if (!luaVmHold(true)) {
        lua::pushstring(L, "luavm / luahget detours could not be put in (see Logs\\ducielperf.log)");
        return 1;
    }
    lua::settop(L, 0);
    typedef int(__fastcall * LoadBufferFn)(lua_State, const char *, uint32_t, const char *);
    if (fn<LoadBufferFn>(0x6F5690)(L, k_luavm_bench, (uint32_t)strlen(k_luavm_bench), "=DucielPerf_LuaVmBench") ||
        lua::pcall(L, 0, 0, 0)) {
        luaVmHold(false);
        lua::pushstring(L, "benchmark did not load");
        return 1;
    }
    bool vm0 = g_sw_luavm.on, hg0 = g_sw_luahget.on;
    lua::getglobal(L, "DucielPerf_LuaVmBenchList"); // 1
    static char out[4096];
    size_t ol = 0;
    ol += (size_t)snprintf(out + ol, sizeof out - ol, "%-22s %9s %9s %9s %7s\n", "benchmark", "client", "lookups",
                           "new VM", "speedup");
    LOG("luavm bench (best of %d): benchmark, client ms, luahget ms, luavm+luahget ms, speedup", reps);
    double geo = 0;
    int n = 0, differ = 0;
    for (int i = 1;; i++) {
        lua::pushnumber(L, i);
        lua::gettable(L, 1); // 2: {name, fn}
        if (lua::type(L, 2) != lua::TTABLE) {
            lua::settop(L, 1);
            break;
        }
        lua::pushnumber(L, 1);
        lua::gettable(L, 2);
        char name[64];
        snprintf(name, sizeof name, "%s", lua::tostring(L, -1) ? lua::tostring(L, -1) : "?");
        lua::settop(L, 2);
        double best[3] = {1e30, 1e30, 1e30};
        char sum[3][48] = {};
        bool failed = false;
        for (int r = 0; r < reps && !failed; r++)
            for (int m = 0; m < 3 && !failed; m++) {
                g_sw_luahget.on = m >= 1;
                g_sw_luavm.on = m == 2;
                lua::pushnumber(L, 2);
                lua::gettable(L, 2); // the function
                double t0 = qpcMs();
                int st = lua::pcall(L, 0, 1, 0);
                double t = qpcMs() - t0;
                g_sw_luavm.on = vm0;
                g_sw_luahget.on = hg0;
                if (st) {
                    LOG("luavm bench %s: error %s", name, lua::tostring(L, -1) ? lua::tostring(L, -1) : "?");
                    failed = true;
                } else {
                    if (t < best[m]) best[m] = t;
                    snprintf(sum[m], sizeof sum[m], "%.17g", lua::tonumber(L, -1));
                }
                lua::settop(L, 2);
            }
        lua::settop(L, 1);
        if (failed) {
            ol += (size_t)snprintf(out + ol, sizeof out - ol, "%-22s error (see the log)\n", name);
            continue;
        }
        bool same = !strcmp(sum[0], sum[1]) && !strcmp(sum[0], sum[2]);
        if (!same) differ++;
        double ratio = best[0] / best[2];
        geo += log(ratio);
        n++;
        LOG("luavm bench %-22s %9.2f %9.2f %9.2f %6.2fx%s", name, best[0], best[1], best[2], ratio,
            same ? "" : "  RESULTS DIFFER");
        if (ol < sizeof out - 100)
            ol += (size_t)snprintf(out + ol, sizeof out - ol, "%-22s %9.2f %9.2f %9.2f %6.2fx%s\n", name, best[0],
                                   best[1], best[2], ratio, same ? "" : "  RESULTS DIFFER");
    }
    if (n) {
        double g = exp(geo / n);
        LOG("luavm bench: geometric mean %.2fx over %d, %d with different results", g, n, differ);
        if (ol < sizeof out - 100)
            ol += (size_t)snprintf(out + ol, sizeof out - ol, "geometric mean %.2fx; results %s\n", g,
                                   differ ? "DIFFER (see the log)" : "identical");
    }
    luaVmHold(false);
    lua::settop(L, 0);
    lua::pushstring(L, out);
    return 1;
}

int __fastcall luaStats(lua_State L) {
    using lua::setField;
    lua::statsTable(L);
    setField(L, 1, "vmInstalled", g_sw_luavm.installed ? 1 : 0);
    setField(L, 1, "vmOn", g_sw_luavm.active() ? 1 : 0);
    setField(L, 1, "hgetInstalled", g_sw_luahget.installed ? 1 : 0);
    setField(L, 1, "hgetOn", g_sw_luahget.active() ? 1 : 0);
    setField(L, 1, "entries", (double)g_entries);
    return 1;
}

} // namespace

bool installLuaVm() {
    int vm = config_int("luavm", 0), hg = config_int("luahget", 0);
    if (vm < 0 && hg < 0) {
        LOG("perf: luavm / luahget not installed (-1 in ducielperf.cfg)");
        return false;
    }
    if (!codeOk()) {
        LOG("luavm: not installed");
        return false;
    }
    // 1.0: the detours go in at startup only for a switch that starts on; else when it is
    // switched on (syncHooks).
    bool ok = true;
    if (vm > 0) ok &= hook(0x6F8720, &executeDetour, &o_execute, "luaV_execute");
    if (hg > 0) {
        ok &= hook(0x6FA700, &getNumDetour, &o_getnum, "luaH_getnum");
        ok &= hook(0x6FA760, &getStrDetour, &o_getstr, "luaH_getstr");
        ok &= hook(0x6FA7A0, &getDetour, &o_get, "luaH_get");
    }
    if (!ok) {
        LOG("luavm: a hook failed: not installed");
        return false;
    }
    g_sw_luavm.installed = vm >= 0;
    g_sw_luavm.on = vm > 0;
    g_sw_luahget.installed = hg >= 0;
    g_sw_luahget.on = hg > 0;
    g_vm_hooked = vm > 0;
    g_hg_hooked = hg > 0;
    LOG("luavm: installed, interpreter %s, table lookups %s", vm < 0 ? "not installed" : vm ? "on" : "off",
        hg < 0 ? "not installed" : hg ? "on" : "off");
    return true;
}

void luaVmNewState() {
    if (!g_sw_luavm.installed && !g_sw_luahget.installed) return;
    if (!codeOk() && (g_sw_luavm.on || g_sw_luahget.on)) {
        g_sw_luavm.on = g_sw_luahget.on = false;
        syncHooks(); // our detours out
        LOG("luavm: switched off (a function it replaces or inlines was changed after start)");
    }
    if (g_entries) LOG("luavm: %ld runs in the new VM so far", (long)g_entries);
}

bool setLuaVm(bool on) { return setSwitch(g_sw_luavm, on, "luavm"); }
bool setLuaHGet(bool on) { return setSwitch(g_sw_luahget, on, "luahget"); }

bool luaVmHold(bool hold) {
    g_hold = hold;
    if (syncHooks()) return true;
    if (hold) {
        g_hold = false;
        syncHooks();
    }
    return false;
}

void registerLuaVmLua() {
    lua::registerFunction("DucielPerf_LuaVm", &luaVm);
    lua::registerFunction("DucielPerf_LuaHGet", &luaHGet);
    lua::registerFunction("DucielPerf_LuaVmBench", &luaBench);
    lua::registerFunction("DucielPerf_GetLuaVmStats", &luaStats);
}

} // namespace perf
