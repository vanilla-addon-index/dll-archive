// Lua -> C call measurement (0.9.36, diagnostics): every C function the Lua VM
// calls (the game's API: UnitHealth, frame:SetValue, GetName...; DLL functions)
// timed one by one, to see which ones cost the most and pick what to speed up.
//
// The VM calls every C function at one place, luaD_precall:
//   0x6F61A6  mov ecx,esi / call edi / shl eax,4      (8B CE FF D7 C1 E0 04)
// While measuring, those 7 bytes become `call thunk` + 2 nops; the thunk calls
// dp_lc_call(L, f), which times f and returns its result count, then does the
// shl itself. The function-pointer check just before (call 0x42A320) is not
// touched. Nothing is patched outside a measurement, and the bytes are checked
// before patching (another DLL's patch there: not measured).
//
// Times are self times (calls made from inside the function, e.g. a C function
// calling back into Lua, are subtracted), from rdtsc. A Lua error leaves its C
// functions through longjmp: their frames are dropped when the next call starts
// at a higher stack address.
//
// Names: the client registers its functions and frame methods from {name,
// function} tables in its data; the function's address is looked up there.
// Other functions are shown as module+offset.
//
// Lua: DucielPerf_LuaCalls(on) start / stop; stopping writes the report (top 40
// by self time) to Logs\ducielperf.log and returns a short summary string.
#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "alloctrack_core.h"
#include "framestats.h"
#include "perf.h"
#include "../core/timing.h"

namespace {

constexpr uintptr_t ADDR_SITE = 0x6F61A6;
const uint8_t k_site[7] = {0x8B, 0xCE, 0xFF, 0xD7, 0xC1, 0xE0, 0x04};

struct Rec {
    uint32_t f;
    uint32_t calls;
    uint64_t self, incl;
};
constexpr int N_REC = 8192; // power of two
Rec g_rec[N_REC];
uint32_t g_full;

struct Frame {
    uint32_t sp;
    uint64_t t0, child;
};
Frame g_frames[256];
int g_depth;
bool g_on;
int64_t g_qpc0, g_qpc1;
uint64_t g_tsc0, g_tsc1;

Rec *recOf(uint32_t f) {
    uint32_t h = (f * 0x9E3779B1u) >> 19 & (N_REC - 1);
    for (int probe = 0; probe < 64; probe++, h = (h + 1) & (N_REC - 1)) {
        if (g_rec[h].f == f) return &g_rec[h];
        if (!g_rec[h].f) {
            g_rec[h].f = f;
            return &g_rec[h];
        }
    }
    g_full++;
    return nullptr;
}

// --- Callers (0.9.36b): the Lua function that made each C call ------------------------
// Same call-record walk as alloctrack (alloctrack_core.h): the newest Lua (not C)
// function on L's call records; its Proto gives the addon folder (the bucket),
// the file and the line where the function is defined (Proto +0x3C).
alloctrack::State g_at;

struct Pair {
    uint32_t f, proto;
    int32_t bucket;
    uint32_t line, calls;
    uint64_t self;
    char file[56]; // source tail, copied (the Proto may be freed later)
};
constexpr int N_PAIR = 16384; // power of two
Pair g_pairs[N_PAIR];
uint32_t g_pairs_full;

// The calling Lua function's Proto (0 = none: the engine called).
uint32_t callerProto(uint32_t L) {
    using alloctrack::rd32;
    using alloctrack::rd8;
    if (L < 0x10000) return 0;
    uint32_t ci = rd32(L + 0x14), base_ci = rd32(L + 0x28), end_ci = rd32(L + 0x24);
    uint32_t stack = rd32(L + 0x1C), stack_last = rd32(L + 0x18);
    if (ci < base_ci || ci > end_ci || ((ci - base_ci) % 0x18) != 0) return 0;
    for (int i = 0; i < alloctrack::MAX_WALK && ci > base_ci; i++, ci -= 0x18) {
        uint32_t base = rd32(ci);
        if (base < stack + 16 || base > stack_last) return 0;
        uint32_t func = base - 16;
        if (rd32(func) != 6) continue;
        uint32_t cl = rd32(func + 8);
        if (cl < 0x10000 || rd8(cl + 6)) continue; // C function: look further down
        uint32_t proto = rd32(cl + 0x0C);
        return proto >= 0x10000 ? proto : 0;
    }
    return 0;
}

Pair *pairOf(uint32_t f, uint32_t proto) {
    uint32_t h = ((f * 0x9E3779B1u) ^ (proto * 0x85EBCA6Bu)) >> 18 & (N_PAIR - 1);
    for (int probe = 0; probe < 64; probe++, h = (h + 1) & (N_PAIR - 1)) {
        Pair &p = g_pairs[h];
        if (p.f == f && p.proto == proto) return &p;
        if (!p.f) {
            p.f = f, p.proto = proto;
            p.bucket = alloctrack::B_ENGINE;
            if (proto) {
                uint32_t src = alloctrack::rd32(proto + 0x20);
                p.line = alloctrack::rd32(proto + 0x3C);
                if (src >= 0x10000) {
                    p.bucket = alloctrack::bucketForSource(g_at, src);
                    uint32_t len = alloctrack::rd32(src + 0x0C);
                    const char *s = (const char *)(uintptr_t)(src + 0x10);
                    uint32_t from = len > sizeof p.file - 1 ? len - (sizeof p.file - 1) : 0;
                    memcpy(p.file, s + from, len - from);
                    p.file[len - from] = 0;
                }
            }
            return &p;
        }
    }
    g_pairs_full++;
    return nullptr;
}

} // namespace

extern "C" int __cdecl dp_lc_call(lua_State L, lua_CFunction f) {
    uint32_t sp = (uint32_t)(uintptr_t)__builtin_frame_address(0);
    // Frames left by a longjmp (a Lua error) are at or below this call's stack.
    while (g_depth > 0 && g_frames[g_depth - 1].sp <= sp) g_depth--;
    if (!g_on || g_depth >= 256) return f(L);
    uint32_t proto = callerProto((uint32_t)(uintptr_t)L); // before the call: L's records as the caller left them
    Frame &fr = g_frames[g_depth++];
    fr.sp = sp;
    fr.child = 0;
    fr.t0 = __rdtsc();
    int r = f(L);
    uint64_t dt = __rdtsc() - g_frames[g_depth - 1].t0;
    uint64_t child = g_frames[g_depth - 1].child;
    g_depth--;
    if (g_depth > 0) g_frames[g_depth - 1].child += dt;
    uint64_t self = dt > child ? dt - child : 0;
    if (Rec *rec = recOf((uint32_t)(uintptr_t)f)) {
        rec->calls++;
        rec->incl += dt;
        rec->self += self;
    }
    if (Pair *p = pairOf((uint32_t)(uintptr_t)f, proto)) {
        p->calls++;
        p->self += self;
    }
    return r;
}

// The site's replacement: same registers as the client's `mov ecx,esi / call edi`,
// result shifted like its `shl eax,4`.
__asm__(".intel_syntax noprefix\n"
        ".text\n"
        ".globl _dp_lc_thunk\n"
        ".p2align 4\n"
        "_dp_lc_thunk:\n"
        " push edi\n"
        " push esi\n"
        " call _dp_lc_call\n"
        " add esp, 8\n"
        " shl eax, 4\n"
        " ret\n"
        ".att_syntax prefix\n");
extern "C" void dp_lc_thunk();

namespace perf {
namespace {

int64_t qpc() { return timing::now(); }

// Name of a client function from its {name, function} registration entries.
const char *clientName(uint32_t f) {
    if (f < 0x401000 || f >= 0x7FF000) return nullptr;
    for (uint32_t p = 0x7FF004; p + 4 <= 0xCFB000; p += 4) {
        if (*(const uint32_t *)(uintptr_t)p != f) continue;
        uint32_t s = *(const uint32_t *)(uintptr_t)(p - 4);
        if (s < 0x7FF000 || s >= 0xCFB000) continue;
        const char *n = (const char *)(uintptr_t)s;
        int i = 0;
        while (i < 64 && ((n[i] >= 'A' && n[i] <= 'Z') || (n[i] >= 'a' && n[i] <= 'z') ||
                          (n[i] >= '0' && n[i] <= '9') || n[i] == '_'))
            i++;
        if (i >= 2 && !n[i]) return n;
    }
    return nullptr;
}

double tscPerMs() {
    double ms = timing::ms(g_qpc1 - g_qpc0);
    return ms > 0 ? (double)(g_tsc1 - g_tsc0) / ms : 0;
}

char g_summary[1024];

void report() {
    double secs = (double)(g_qpc1 - g_qpc0) / (double)timing::freq();
    double per_ms = tscPerMs();
    if (secs <= 0 || per_ms <= 0) return;
    uint64_t calls = 0, self = 0;
    uint32_t nfuncs = 0;
    for (const Rec &r : g_rec) calls += r.calls, self += r.self, nfuncs += r.f != 0;
    LOG("luacalls: %.1f s, %llu C function calls (%.0f/s), %.2f ms of every second in C functions (self time), "
        "%u functions%s",
        secs, (unsigned long long)calls, calls / secs, (double)self / per_ms / secs, nfuncs,
        g_full ? " (table full: some not counted)" : "");
    static bool used[N_REC];
    memset(used, 0, sizeof used);
    int len = snprintf(g_summary, sizeof g_summary, "%.0f s, %.0f C calls/s, %.2f ms/s in C. Top:", secs, calls / secs,
                       (double)self / per_ms / secs);
    for (int k = 0; k < 40; k++) {
        int best = -1;
        for (int i = 0; i < N_REC; i++)
            if (g_rec[i].f && !used[i] && (best < 0 || g_rec[i].self > g_rec[best].self)) best = i;
        if (best < 0 || !g_rec[best].calls) break;
        used[best] = true;
        const Rec &r = g_rec[best];
        char name[160];
        const char *cn = clientName(r.f);
        if (cn) snprintf(name, sizeof name, "%s  (WoW.exe 0x%06X)", cn, r.f);
        else fstats::wd::formatAddress(name, sizeof name, r.f);
        double self_ms_s = (double)r.self / per_ms / secs;
        LOG("luacalls:   %7.3f ms/s self  %7.3f incl  %8.0f calls/s  %6.0f ns/call  %s", self_ms_s,
            (double)r.incl / per_ms / secs, r.calls / secs, (double)r.self / per_ms * 1e6 / r.calls, name);
        if (k < 8 && len < (int)sizeof g_summary - 80)
            len += snprintf(g_summary + len, sizeof g_summary - len, " %s %.2f;", cn ? cn : "(DLL)", self_ms_s);
        // Who calls it: the Lua functions behind 90% of its time (at most 6) for the top 12.
        if (k < 12) {
            static bool pused[N_PAIR];
            memset(pused, 0, sizeof pused);
            uint64_t shown = 0;
            for (int j = 0; j < 6 && shown * 10 < r.self * 9; j++) {
                int pb = -1;
                for (int i = 0; i < N_PAIR; i++)
                    if (g_pairs[i].f == r.f && !pused[i] && (pb < 0 || g_pairs[i].self > g_pairs[pb].self)) pb = i;
                if (pb < 0) break;
                pused[pb] = true;
                const Pair &p = g_pairs[pb];
                shown += p.self;
                if (!p.proto)
                    LOG("luacalls:        %5.1f%%  %8.0f calls/s  (game engine, no Lua function)",
                        r.self ? 100.0 * p.self / r.self : 0.0, p.calls / secs);
                else
                    LOG("luacalls:        %5.1f%%  %8.0f calls/s  %s: function at line %u of ...%s",
                        r.self ? 100.0 * p.self / r.self : 0.0, p.calls / secs, g_at.buckets[p.bucket].name, p.line,
                        p.file);
            }
        }
    }

    // C time by addon (the addon of the Lua function that made the call).
    static uint64_t by_addon[alloctrack::MAX_BUCKETS];
    static uint64_t calls_addon[alloctrack::MAX_BUCKETS];
    memset(by_addon, 0, sizeof by_addon);
    memset(calls_addon, 0, sizeof calls_addon);
    for (const Pair &p : g_pairs)
        if (p.f && p.bucket >= 0 && p.bucket < alloctrack::MAX_BUCKETS) by_addon[p.bucket] += p.self, calls_addon[p.bucket] += p.calls;
    LOG("luacalls: C function time by calling addon%s:", g_pairs_full ? " (caller table full: some not counted)" : "");
    static bool aused[alloctrack::MAX_BUCKETS];
    memset(aused, 0, sizeof aused);
    for (int k = 0; k < 20; k++) {
        int best = -1;
        for (int i = 0; i < g_at.count; i++)
            if (!aused[i] && by_addon[i] && (best < 0 || by_addon[i] > by_addon[best])) best = i;
        if (best < 0) break;
        aused[best] = true;
        LOG("luacalls:   %7.3f ms/s  %8.0f calls/s  %s", (double)by_addon[best] / per_ms / secs, calls_addon[best] / secs,
            g_at.buckets[best].name);
    }
}

// Applied at the end of a frame only (onSceneEnd): no Lua call is running then.
// Patching the site from inside a call made there would make that call return
// into the middle of the new instruction.
volatile int g_want = -1; // -1 nothing to do, 0 stop, 1 start
bool g_has_summary;

bool setOn(bool on) {
    if (on == g_on) return true;
    if (on) {
        if (memcmp((const void *)ADDR_SITE, k_site, sizeof k_site) != 0) {
            LOG("luacalls: the Lua C-call site (0x6F61A6) was changed by another DLL: not measured");
            return false;
        }
        memset(g_rec, 0, sizeof g_rec);
        g_full = 0;
        memset(g_pairs, 0, sizeof g_pairs);
        g_pairs_full = 0;
        alloctrack::init(g_at);
        g_depth = 0;
        fstats::wd::refreshModuleTable();
        g_qpc0 = qpc();
        g_tsc0 = __rdtsc();
        g_on = true;
        uint8_t b[7] = {0xE8, 0, 0, 0, 0, 0x90, 0x90};
        uint32_t rel = (uint32_t)(uintptr_t)&dp_lc_thunk - (uint32_t)(ADDR_SITE + 5);
        memcpy(b + 1, &rel, 4);
        patch_bytes(ADDR_SITE, b, sizeof b);
        LOG("luacalls: measuring");
    } else {
        patch_bytes(ADDR_SITE, k_site, sizeof k_site); // calls in progress still return through the thunk
        g_on = false;
        g_qpc1 = qpc();
        g_tsc1 = __rdtsc();
        report();
        g_has_summary = true;
    }
    return true;
}

// DucielPerf_LuaCalls(on): asks to start (clears the last summary) or stop at the
// end of this frame. DucielPerf_LuaCalls() with no argument: 1 while measuring,
// else the summary of the last measurement (string) or nil.
int __fastcall luaLuaCalls(lua_State L) {
    if (lua::gettop(L) >= 1) {
        bool on = lua::argOn(L, 1);
        if (on) g_has_summary = false;
        g_want = on ? 1 : 0;
        lua::pushnumber(L, 1);
        return 1;
    }
    if (g_on || g_want == 1) lua::pushnumber(L, 1);
    else if (g_has_summary) lua::pushstring(L, g_summary);
    else lua::pushnil(L);
    return 1;
}

} // namespace

void luaCallsOnSceneEnd() {
    int w = g_want;
    if (w < 0) return;
    g_want = -1;
    setOn(w == 1);
}

void luaCallsNewState() {
    if (g_on) g_want = 0; // a /reload: stop at the next frame end, figures to the log
}

void registerLuaCallsLua() { lua::registerFunction("DucielPerf_LuaCalls", &luaLuaCalls); }

} // namespace perf
