// GUID lookup measurement (0.9.35, diagnostics): how often the client looks
// an object up by GUID and what it costs, to decide whether speeding it up
// is worth it. Nothing is hooked until a measurement runs.
//
//   0x468460  ClntObjMgr::ObjectPtr(typeMask; file, guid, line): 1090 call sites
//             (every Unit* function, nameplates, SuperWoW GUID calls...)
//     -> 0x464870  null-GUID check
//       -> 0x464890  GetActiveObjectPtrByGuid, __stdcall(guidLow, guidHigh) -> object
//
// 0x464890 walks one bucket of the object manager's hash table ([0xB41414]:
// mask +0x24, buckets +0x1C, 12 bytes each: link offset +0, first node +8;
// node: hash +0x18, GUID +0x30/+0x34, next at node + link + 4). Its cost is
// the bucket length, so the measurement counts the nodes each lookup visits
// (its own read-only walk of the same bucket, after the client's) and the
// time inside the client's function (rdtsc), and on request the whole
// table: buckets, objects, longest bucket.
//
// Lua:
//   DucielPerf_GuidStats(on)       start (clears the counters) / stop
//   DucielPerf_GetGuidStats([t])   -> t: on, seconds, calls, found, nodes, maxNodes,
//                                     bins1..bins6 (1, 2, 3-4, 5-8, 9-16, 17+ nodes),
//                                     ns (time per call, rdtsc overhead removed),
//                                     msPerSecond, buckets, objects, longest, empty
// Stopping writes the same figures to Logs\ducielperf.log.
#include <windows.h>
#include <intrin.h>
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "framestats.h"
#include "perf.h"
#include "../core/timing.h"

namespace perf {
namespace {

constexpr uintptr_t ADDR_LOOKUP = 0x464890;
constexpr uintptr_t ADDR_OBJMGR = 0xB41414;

typedef uint32_t(__stdcall *LookupFn)(uint32_t lo, uint32_t hi);
LookupFn o_lookup;

struct Stats {
    uint64_t calls, found, nodes, cycles;
    uint32_t max_nodes;
    uint32_t bins[6];
};
Stats g_st;
bool g_on;
int64_t g_qpc0, g_qpc1; // measurement window
uint64_t g_tsc0, g_tsc1;
double g_tsc_overhead; // cycles of an empty rdtsc pair

int binOf(uint32_t n) { return n <= 1 ? 0 : n == 2 ? 1 : n <= 4 ? 2 : n <= 8 ? 3 : n <= 16 ? 4 : 5; }

// --- Callers (0.9.35b): who asks, by the client's return address --------------------------
// ObjectPtr receives the caller's source file and line (asserts), which name the caller.
constexpr uintptr_t ADDR_OBJECTPTR = 0x468460; // __fastcall(typeMask, file; guidLow, guidHigh, line), ret 0xC
typedef uint32_t(__fastcall *ObjectPtrFn)(uint32_t mask, const char *file, uint32_t lo, uint32_t hi, uint32_t line);
ObjectPtrFn o_objectPtr;

struct Caller {
    uint32_t ret, file, line, mask;
    uint64_t calls;
};
constexpr int N_CALLERS = 1024; // power of two
Caller g_callers[N_CALLERS];
uint64_t g_typed_calls, g_callers_full;

// Same GUID asked again: the last one, and a 64-entry direct-mapped cache (what a
// small cache in front of the lookup would answer).
uint32_t g_last_lo, g_last_hi;
uint64_t g_repeat_last, g_cache64_hits;
uint32_t g_cache64[64][2];

// --- Stacks: 1 call in 1024 records the return addresses on its stack -------------------
// (inclusive: each address once per sample, like the watchdog's "on the stack").
struct StackAddr {
    uint32_t a, n;
};
constexpr int N_STACK = 4096; // power of two
StackAddr g_stack[N_STACK];
uint32_t g_samples, g_stack_full;

void sampleStack() {
    uint32_t sp = (uint32_t)(uintptr_t)__builtin_frame_address(0);
    uint32_t top = __readfsdword(4); // NT_TIB.StackBase
    if (sp >= top) return;
    uint32_t n = (top - sp) / 4;
    if (n > 768) n = 768; // 3 KB of stack
    const uint32_t *p = (const uint32_t *)(uintptr_t)sp;
    uint32_t seen[48], nseen = 0;
    g_samples++;
    for (uint32_t i = 0; i < n && nseen < 48; i++) {
        uint32_t a = p[i];
        if (a < 0x401000) continue;
        bool exe = a < 0x7FF000;
        if (!exe && (a < 0x10000000 || !fstats::wd::isModuleAddress(a))) continue;
        bool dup = false;
        for (uint32_t k = 0; k < nseen && !dup; k++) dup = seen[k] == a;
        if (dup) continue;
        seen[nseen++] = a;
        uint32_t h = (a * 0x9E3779B1u) >> 20 & (N_STACK - 1);
        for (int probe = 0; probe < 64; probe++, h = (h + 1) & (N_STACK - 1)) {
            if (g_stack[h].a == a) {
                g_stack[h].n++;
                break;
            }
            if (!g_stack[h].a) {
                g_stack[h].a = a, g_stack[h].n = 1;
                break;
            }
            if (probe == 63) g_stack_full++;
        }
    }
}

void logStacks() {
    if (!g_samples) return;
    static bool used[N_STACK];
    memset(used, 0, sizeof used);
    LOG("guidstats: on the stack of %u sampled lookups (1 in 1024; addresses seen in more than 5%%):", g_samples);
    for (int k = 0; k < 40; k++) {
        int best = -1;
        for (int i = 0; i < N_STACK; i++)
            if (g_stack[i].a && !used[i] && (best < 0 || g_stack[i].n > g_stack[best].n)) best = i;
        if (best < 0 || g_stack[best].n * 20 < g_samples) break;
        used[best] = true;
        char name[160];
        fstats::wd::formatAddress(name, sizeof name, g_stack[best].a);
        LOG("guidstats:   %5.1f%%  %s", 100.0 * g_stack[best].n / g_samples, name);
    }
}

uint32_t __fastcall objectPtrDetour(uint32_t mask, const char *file, uint32_t lo, uint32_t hi, uint32_t line) {
    uint32_t ret = (uint32_t)(uintptr_t)__builtin_return_address(0);
    if ((++g_typed_calls & 1023) == 0) sampleStack();
    uint32_t i = (ret * 0x9E3779B1u) >> 22 & (N_CALLERS - 1);
    for (int probe = 0; probe < N_CALLERS; probe++, i = (i + 1) & (N_CALLERS - 1)) {
        Caller &c = g_callers[i];
        if (c.ret == ret) {
            c.calls++;
            break;
        }
        if (!c.ret) {
            c.ret = ret, c.file = (uint32_t)(uintptr_t)file, c.line = line, c.mask = mask, c.calls = 1;
            break;
        }
        if (probe == N_CALLERS - 1) g_callers_full++;
    }
    return o_objectPtr(mask, file, lo, hi, line);
}

// A client string (source file name) to print, or nullptr.
const char *clientString(uint32_t p) {
    if (p < 0x401000 || p >= 0xD26000) return nullptr;
    const char *s = (const char *)(uintptr_t)p;
    for (int i = 0; i < 200; i++)
        if (!s[i]) return s;
    return nullptr;
}

void logCallers() {
    // The 25 callers with the most calls (simple selection: the table is small).
    static bool used[N_CALLERS];
    memset(used, 0, sizeof used);
    LOG("guidstats: ObjectPtr callers (%llu calls through ObjectPtr, %llu not counted: table full):",
        (unsigned long long)g_typed_calls, (unsigned long long)g_callers_full);
    for (int k = 0; k < 25; k++) {
        int best = -1;
        for (int i = 0; i < N_CALLERS; i++)
            if (g_callers[i].ret && !used[i] && (best < 0 || g_callers[i].calls > g_callers[best].calls)) best = i;
        if (best < 0) break;
        used[best] = true;
        const Caller &c = g_callers[best];
        const char *f = clientString(c.file);
        const char *slash = f ? strrchr(f, '\\') : nullptr;
        LOG("guidstats:   %5.1f%%  %llu  from 0x%08X  %s:%u  (type mask 0x%X)",
            g_typed_calls ? 100.0 * (double)c.calls / (double)g_typed_calls : 0.0, (unsigned long long)c.calls, c.ret,
            f ? (slash ? slash + 1 : f) : "?", c.line, c.mask);
    }
}

// Nodes the client visits for (lo, hi): its walk, read only.
uint32_t walkLength(uint32_t lo, uint32_t hi) {
    uint32_t m = rd<uint32_t>(ADDR_OBJMGR);
    if (!m) return 0;
    uint32_t mask = rd<uint32_t>(m + 0x24);
    if (mask == 0xFFFFFFFF) return 0;
    uint32_t bucket = rd<uint32_t>(m + 0x1C) + (lo & mask) * 12;
    uint32_t link = rd<uint32_t>(bucket);
    uint32_t n = 0;
    for (uint32_t node = rd<uint32_t>(bucket + 8); node && !(node & 1); node = rd<uint32_t>(node + link + 4)) {
        n++;
        if (rd<uint32_t>(node + 0x18) == lo && rd<uint32_t>(node + 0x30) == lo && rd<uint32_t>(node + 0x34) == hi)
            break;
        if (n > 100000) break; // a broken chain: stop counting
    }
    return n;
}

uint32_t __stdcall lookupDetour(uint32_t lo, uint32_t hi) {
    uint64_t t0 = __rdtsc();
    uint32_t r = o_lookup(lo, hi);
    uint64_t t1 = __rdtsc();
    g_st.calls++;
    g_st.cycles += t1 - t0;
    if (r) g_st.found++;
    if (lo == g_last_lo && hi == g_last_hi) g_repeat_last++;
    g_last_lo = lo, g_last_hi = hi;
    uint32_t *slot = g_cache64[(lo ^ (lo >> 6) ^ hi) & 63];
    if (slot[0] == lo && slot[1] == hi) g_cache64_hits++;
    else slot[0] = lo, slot[1] = hi;
    uint32_t n = walkLength(lo, hi);
    g_st.nodes += n;
    if (n > g_st.max_nodes) g_st.max_nodes = n;
    g_st.bins[binOf(n)]++;
    return r;
}

struct Table {
    uint32_t buckets, objects, longest, empty;
};
Table tableStats() {
    Table t = {};
    uint32_t m = rd<uint32_t>(ADDR_OBJMGR);
    if (!m) return t;
    uint32_t mask = rd<uint32_t>(m + 0x24);
    if (mask == 0xFFFFFFFF) return t;
    uint32_t base = rd<uint32_t>(m + 0x1C);
    t.buckets = mask + 1;
    for (uint32_t b = 0; b <= mask; b++) {
        uint32_t bucket = base + b * 12, link = rd<uint32_t>(bucket), n = 0;
        for (uint32_t node = rd<uint32_t>(bucket + 8); node && !(node & 1) && n < 100000;
             node = rd<uint32_t>(node + link + 4))
            n++;
        t.objects += n;
        if (n > t.longest) t.longest = n;
        if (!n) t.empty++;
    }
    return t;
}

int64_t qpc() { return timing::now(); }

double seconds() { return (double)((g_on ? qpc() : g_qpc1) - g_qpc0) / (double)timing::freq(); }

// Nanoseconds per lookup inside the client's function.
double nsPerCall() {
    if (!g_st.calls) return 0;
    uint64_t tsc1 = g_on ? __rdtsc() : g_tsc1;
    double secs = seconds();
    if (secs <= 0 || tsc1 <= g_tsc0) return 0;
    double tsc_per_ns = (double)(tsc1 - g_tsc0) / (secs * 1e9);
    double cyc = (double)g_st.cycles / (double)g_st.calls - g_tsc_overhead;
    return cyc > 0 ? cyc / tsc_per_ns : 0;
}

void logReport(const char *why) {
    Table t = tableStats();
    double secs = seconds(), ns = nsPerCall();
    double avg = g_st.calls ? (double)g_st.nodes / (double)g_st.calls : 0;
    LOG("guidstats (%s): %.1f s, %llu lookups (%.0f/s), %llu found, %.2f nodes per lookup (max %u; 1: %u, 2: %u, "
        "3-4: %u, 5-8: %u, 9-16: %u, 17+: %u), %.0f ns per lookup = %.3f ms per second; table: %u buckets, %u "
        "objects, longest bucket %u, %u empty",
        why, secs, (unsigned long long)g_st.calls, secs > 0 ? g_st.calls / secs : 0, (unsigned long long)g_st.found,
        avg, g_st.max_nodes, g_st.bins[0], g_st.bins[1], g_st.bins[2], g_st.bins[3], g_st.bins[4], g_st.bins[5], ns,
        secs > 0 ? ns * g_st.calls / secs / 1e6 : 0, t.buckets, t.objects, t.longest, t.empty);
    LOG("guidstats: same GUID as the previous lookup %.1f%%, found by a 64-entry cache %.1f%%",
        g_st.calls ? 100.0 * (double)g_repeat_last / (double)g_st.calls : 0.0,
        g_st.calls ? 100.0 * (double)g_cache64_hits / (double)g_st.calls : 0.0);
    logCallers();
    logStacks();
}

bool setOn(bool on) {
    if (on == g_on) return true;
    if (on) {
        g_st = Stats();
        memset(g_callers, 0, sizeof g_callers);
        memset(g_cache64, 0, sizeof g_cache64);
        memset(g_stack, 0, sizeof g_stack);
        g_samples = g_stack_full = 0;
        fstats::wd::refreshModuleTable();
        g_typed_calls = g_callers_full = g_repeat_last = g_cache64_hits = 0;
        g_last_lo = g_last_hi = 0;
        // Cost of the two rdtsc reads themselves, removed from the per-call time.
        uint64_t best = ~0ull;
        for (int i = 0; i < 1000; i++) {
            uint64_t a = __rdtsc(), b = __rdtsc();
            if (b - a < best) best = b - a;
        }
        g_tsc_overhead = (double)best;
        g_qpc0 = qpc();
        g_tsc0 = __rdtsc();
    }
    if (!hook_set_enabled(ADDR_LOOKUP, (void *)&lookupDetour, (void **)&o_lookup, on, "GetActiveObjectPtrByGuid"))
        return false;
    if (!hook_set_enabled(ADDR_OBJECTPTR, (void *)&objectPtrDetour, (void **)&o_objectPtr, on, "ObjectPtr")) {
        if (on) hook_set_enabled(ADDR_LOOKUP, (void *)&lookupDetour, (void **)&o_lookup, false, "GetActiveObjectPtrByGuid");
        return false;
    }
    g_on = on;
    if (!on) {
        g_qpc1 = qpc();
        g_tsc1 = __rdtsc();
        logReport("stopped");
    } else {
        LOG("guidstats: measuring");
    }
    return true;
}

using lua::setField;

int __fastcall luaGuidStats(lua_State L) {
    bool on = lua::argOn(L, 1);
    if (setOn(on) && g_on) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

int __fastcall luaGetGuidStats(lua_State L) {
    lua::statsTable(L);
    Table t = tableStats();
    double secs = seconds(), ns = nsPerCall();
    setField(L, 1, "on", g_on ? 1 : 0);
    setField(L, 1, "seconds", secs);
    setField(L, 1, "calls", (double)g_st.calls);
    setField(L, 1, "found", (double)g_st.found);
    setField(L, 1, "nodes", (double)g_st.nodes);
    setField(L, 1, "maxNodes", g_st.max_nodes);
    static const char *const bins[6] = {"bins1", "bins2", "bins3", "bins4", "bins5", "bins6"};
    for (int i = 0; i < 6; i++) setField(L, 1, bins[i], g_st.bins[i]);
    setField(L, 1, "ns", ns);
    setField(L, 1, "msPerSecond", secs > 0 ? ns * (double)g_st.calls / secs / 1e6 : 0);
    setField(L, 1, "buckets", t.buckets);
    setField(L, 1, "objects", t.objects);
    setField(L, 1, "longest", t.longest);
    setField(L, 1, "empty", t.empty);
    return 1;
}

} // namespace

void guidStatsNewState() {
    if (g_on) setOn(false); // keep the figures of a /reload in the log
}

void registerGuidStatsLua() {
    lua::registerFunction("DucielPerf_GuidStats", &luaGuidStats);
    lua::registerFunction("DucielPerf_GetGuidStats", &luaGetGuidStats);
}

} // namespace perf
