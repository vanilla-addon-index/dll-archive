// Event dispatch: unit and bag event coalescing, and delivery measurement (1.0).
// Why and how: docs/event-dispatch.md. Rules: eventcoalesce_core.h, eventstats_core.h.
//
// The client's two event dispatchers (build 5875):
//   0x703E50  FrameScript_SignalEvent, no arguments: __fastcall(ecx = id). Detoured by
//             perf_rostercoalesce.cpp; its per-frame call is 0x703EFB -> 0x702690
//             (__thiscall(frame, record), ret 4).
//   0x703F50  the same with arguments: cdecl(id, format, ...). Reads the event's
//             registered frames at [0xCEEF68] + id * 16 (+0 name, +0xC first node;
//             node +4 next, +8 frame; a set low bit ends the list) and calls, per
//             frame with an OnEvent script, 0x702710(frame, &frame->onEvent, format,
//             va) at 0x704002. 0x702710 is the script runner; ClassicAPI detours it
//             and its RegisterUnitEvent / RegisterGUIDEvent filter swallows the
//             deliveries a frame did not ask for there, before any Lua runs.
//
// Coalescing (settings coalesce_aura, coalesce_health, coalesce_power, coalesce_bags,
// default off, live): a MinHook detour of 0x703F50 decides per signal
// (eventcoalesce::onSignal); the held-back keys are signalled again from SceneEnd
// through 0x703F50 itself, so every other hook (ClassicAPI's filter, scripttime,
// another DLL's detour) sees them as usual. The detour is created the first time a
// class is switched on, from the second rendered frame on (after every other DLL has
// placed its hooks), like rostercoalesce. Its prologue must be the client's
// (55 8B EC 8B 15 68 EF CE 00) or a jump.
//
// Measurement (/dperf events [seconds], DucielPerf_EventStats): while on, the two
// per-frame calls (0x704002, 0x703EFB) go through stubs that time each delivery and
// count luaD_precall (0x6F6050, MinHook, counted only while measuring) during it:
// 0 calls = filtered before Lua, 1 = the handler ran and called nothing, more = it
// did something. Started and stopped at a frame end (no Lua running).
//
// Lua:
//   DucielPerf_GetEventCoalesceStats([t]) -> t
//       installed, aura, health, power, bags (on/off), and per class
//       <class>Passed, <class>Dropped, <class>Trailing, <class>Skipped
//   DucielPerf_EventCoalesce(class [, on]) -> on    class "aura" | "health" | "power" | "bags"
//   DucielPerf_EventStats(on)                       start (1) / stop (0) at the next frame end
//   DucielPerf_EventStats() -> 1 while measuring, else the last summary (string) or nil;
//       the full report goes to Logs\ducielperf.log
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "../core/timing.h"
#include "callsite_core.h"
#include "eventcoalesce_core.h"
#include "eventstats_core.h"
#include "framestats.h"
#include "perf.h"

// --- Thunks -------------------------------------------------------------------------
extern "C" {
void *dp_ec_orig;       // 0x703F50 trampoline
uint32_t dp_es_precalls; // luaD_precall calls while measuring
void *dp_es_precall_orig;
int __cdecl dp_ec_decide(const uint32_t *args);
uint32_t __cdecl dp_es_args(uint32_t frame, uint32_t ref, const char *fmt, void *va, uint32_t ebp);
uint32_t __cdecl dp_es_noarg(uint32_t frame, uint32_t ref);
void dp_ec_detour();
void dp_es_args_thunk();
void dp_es_noarg_thunk();
void dp_es_precall_thunk();
}

// 0x703F50: cdecl(id, format, ...). The decision gets a pointer to the arguments; a
// signal that goes through jumps into the trampoline with the stack untouched (the
// variadic arguments are never copied). A dropped one returns (the callers ignore
// eax; 0 like a dispatch to no frame).
__asm__(".intel_syntax noprefix\n"
        ".text\n"
        ".globl _dp_ec_detour\n"
        ".p2align 4\n"
        "_dp_ec_detour:\n"
        " lea eax, [esp+4]\n"
        " push eax\n"
        " call _dp_ec_decide\n"
        " add esp, 4\n"
        " test eax, eax\n"
        " jz 1f\n"
        " jmp dword ptr [_dp_ec_orig]\n"
        "1:\n"
        " xor eax, eax\n"
        " ret\n"
        // 0x704002 inside 0x703F50: call 0x702710(frame, record, format, va), caller pops.
        // ebp is still 0x703F50's frame: [ebp+8] = event id, [ebp+0xC] = format.
        ".globl _dp_es_args_thunk\n"
        ".p2align 4\n"
        "_dp_es_args_thunk:\n"
        " push ebp\n"
        " push dword ptr [esp+20]\n"
        " push dword ptr [esp+20]\n"
        " push dword ptr [esp+20]\n"
        " push dword ptr [esp+20]\n"
        " call _dp_es_args\n"
        " add esp, 20\n"
        " ret\n"
        // 0x703EFB inside 0x703E50: __thiscall 0x702690(ecx = frame, record), ret 4.
        ".globl _dp_es_noarg_thunk\n"
        ".p2align 4\n"
        "_dp_es_noarg_thunk:\n"
        " push dword ptr [esp+4]\n"
        " push ecx\n"
        " call _dp_es_noarg\n"
        " add esp, 8\n"
        " ret 4\n"
        // luaD_precall 0x6F6050: count, then the client's code with every register as it was.
        ".globl _dp_es_precall_thunk\n"
        ".p2align 4\n"
        "_dp_es_precall_thunk:\n"
        " inc dword ptr [_dp_es_precalls]\n"
        " jmp dword ptr [_dp_es_precall_orig]\n"
        ".att_syntax prefix\n");

namespace perf {

volatile bool g_eventStatsOn;

namespace {

namespace ec = eventcoalesce;
namespace es = eventstats;

constexpr uintptr_t ADDR_SIGNAL = 0x703F50, ADDR_EVENTS = 0xCEEF68, ADDR_NEVENTS = 0xCEEF64;
constexpr uintptr_t SITE_ARGS = 0x704002, RUNNER_ARGS = 0x702710;
constexpr uintptr_t SITE_NOARG = 0x703EFB, RUNNER_NOARG = 0x702690;
constexpr uintptr_t ADDR_PRECALL = 0x6F6050;
// push ebp; mov ebp,esp; mov edx,[0xCEEF68]
const uint8_t k_signal[] = {0x55, 0x8B, 0xEC, 0x8B, 0x15, 0x68, 0xEF, 0xCE, 0x00};
// push ebp; mov ebp,esp; push ecx; push ebx; push esi; mov ebx,edx
const uint8_t k_precall[] = {0x55, 0x8B, 0xEC, 0x51, 0x53, 0x56, 0x8B, 0xDA};

typedef uint32_t(__cdecl *SignalFn)(uint32_t id, const char *fmt, ...);
typedef uint32_t(__cdecl *RunnerFn)(uint32_t frame, uint32_t ref, const char *fmt, void *va);
typedef uint32_t(__fastcall *Runner0Fn)(uint32_t frame, uint32_t edx, uint32_t ref);

ec::State *g_ec;            // allocated when first needed (~70 KB)
es::State *g_es;
int8_t g_cls[es::EVENTS];   // event id -> eventcoalesce class (-1 none)
bool g_classOn[ec::NCLASS]; // settings
bool g_idsKnown;
bool g_installed, g_failed; // 0x703F50 detour
DWORD g_tid;
uint32_t g_frames;

// Measurement state.
volatile int g_esWant = -1; // -1 nothing to do, 0 stop, 1 start (applied at SceneEnd)
uintptr_t g_origArgs, g_origNoarg; // what the patched calls pointed to
bool g_sitesArgs, g_sitesNoarg, g_precallHooked;
int64_t g_esStart, g_esStop;
char g_summary[1024];
bool g_hasSummary;

bool anyClassOn() {
    for (bool b : g_classOn)
        if (b) return true;
    return false;
}

// Event ids by name, from the client's event table (filled at start, extended by
// SuperWoW). Done once, from the second rendered frame on.
void resolveIds() {
    if (g_idsKnown) return;
    memset(g_cls, -1, sizeof g_cls);
    const uint8_t *base = *(const uint8_t *const *)ADDR_EVENTS;
    uint32_t n = *(const uint32_t *)ADDR_NEVENTS;
    if (!base || !n) return;
    if (n > (uint32_t)es::EVENTS) n = es::EVENTS;
    char line[512];
    int p = snprintf(line, sizeof line, "eventcoalesce: %u events;", (unsigned)n);
    for (uint32_t id = 0; id < n; id++) {
        const char *name = *(const char *const *)(base + id * 16);
        if (!name || (uintptr_t)name < 0x10000) continue;
        for (const ec::Named &e : ec::k_events)
            if (strcmp(name, e.name) == 0) {
                g_cls[id] = (int8_t)e.cls;
                if (p < (int)sizeof line - 40) p += snprintf(line + p, sizeof line - p, " %s %u", e.name, (unsigned)id);
            }
    }
    g_idsKnown = true;
    LOG("%s", line);
}

// Nothing is coalesced before the ids are known (g_cls is all 0 = AURA until then).
inline int classOf(uint32_t id) { return g_idsKnown && id < (uint32_t)es::EVENTS ? g_cls[id] : -1; }

bool createDetour() {
    if (g_installed) return true;
    if (g_failed) return false;
    const uint8_t *p = (const uint8_t *)ADDR_SIGNAL;
    const bool client = memcmp(p, k_signal, sizeof k_signal) == 0;
    if (!client && p[0] != 0xE9) {
        LOG("eventcoalesce: 0x703F50 is neither the client's code nor a jump (%02X %02X %02X %02X %02X); not "
            "installed",
            p[0], p[1], p[2], p[3], p[4]);
        g_failed = true;
        return false;
    }
    if (!g_ec) g_ec = new ec::State();
    if (!hook_set_enabled(ADDR_SIGNAL, (void *)&dp_ec_detour, &dp_ec_orig, true, "FrameScript_SignalEventArgs")) {
        LOG("eventcoalesce: detour of 0x703F50 failed; not installed");
        g_failed = true;
        return false;
    }
    g_installed = true;
    LOG("eventcoalesce: installed (0x703F50 %s)", client ? "client's code" : "already detoured by another DLL, chained");
    return true;
}

// --- Measurement ----------------------------------------------------------------------

bool setSite(uintptr_t site, uintptr_t expected, void (*thunk)(), uintptr_t *orig, bool on, const char *what) {
    callsite::Result r = callsite::set((uint8_t *)site, site, on, expected, (uintptr_t)thunk, orig,
                                       [](uint8_t *code, const void *b, size_t n) { patch_bytes((uintptr_t)code, b, n); });
    if (r == callsite::NOT_A_CALL) {
        LOG("eventstats: %s call site 0x%X is not a call; not measured", what, (unsigned)site);
        return false;
    }
    if (r != callsite::OK) LOG("eventstats: %s call site 0x%X: %s", what, (unsigned)site, callsite::resultText(r));
    return true;
}

double msOf(int64_t t) { return timing::ms(t); }

void report() {
    const double secs = (double)(g_esStop - g_esStart) / (double)timing::freq();
    if (secs <= 0 || !g_es) return;
    uint64_t sig = 0, del = 0, fil = 0, idle = 0, work = 0;
    int64_t ticks = 0, wticks = 0;
    for (const es::Event &e : g_es->e) {
        sig += e.signals, del += e.c.deliveries, fil += e.c.filtered, idle += e.c.idle, work += e.c.worked;
        ticks += e.c.ticks, wticks += e.c.workedTicks;
    }
    LOG("eventstats: %.1f s: %.0f events/s signalled, %.0f deliveries/s to frames (%.1f per event): %.0f/s filtered "
        "before Lua, %.0f/s ran and called nothing, %.0f/s did something; %.2f ms/s in deliveries, %.2f ms/s of it "
        "in the ones that did something%s%s",
        secs, sig / secs, del / secs, sig ? (double)del / (double)sig : 0.0, fil / secs, idle / secs, work / secs,
        msOf(ticks) / secs, msOf(wticks) / secs, g_sitesNoarg ? "" : " (argument-less events not measured)",
        g_es->badIds ? " (some deliveries had no event id)" : "");
    LOG("eventstats: per event (per second: signals, deliveries, filtered, idle, worked; ms/s all, ms/s worked), "
        "then the addons it reached:");
    int top[40];
    int n = g_es->top(top, 40);
    const uint8_t *base = *(const uint8_t *const *)ADDR_EVENTS;
    for (int i = 0; i < n; i++) {
        const es::Event &e = g_es->e[top[i]];
        const char *name = base ? *(const char *const *)(base + top[i] * 16) : nullptr;
        LOG("eventstats: %-28s %7.1f %8.1f %8.1f %8.1f %7.1f  %6.3f %6.3f", name ? name : "?", e.signals / secs,
            e.c.deliveries / secs, e.c.filtered / secs, e.c.idle / secs, e.c.worked / secs, msOf(e.c.ticks) / secs,
            msOf(e.c.workedTicks) / secs);
        int pt[6];
        int pn = g_es->topPairs((uint32_t)top[i], pt, 6);
        for (int k = 0; k < pn; k++) {
            const es::Pair &q = g_es->p[pt[k]];
            LOG("eventstats:     %-24s %8.1f %8.1f %8.1f %7.1f  %6.3f %6.3f", q.owner, q.c.deliveries / secs,
                q.c.filtered / secs, q.c.idle / secs, q.c.worked / secs, msOf(q.c.ticks) / secs,
                msOf(q.c.workedTicks) / secs);
        }
    }
    if (g_es->pairsFull) LOG("eventstats: %u deliveries not split by addon (table full)", g_es->pairsFull);
    int len = snprintf(g_summary, sizeof g_summary,
                       "%.0f s: %.0f deliveries/s for %.0f events/s; %.0f%% filtered, %.0f%% idle, %.0f%% did "
                       "something; %.2f ms/s. Most:",
                       secs, del / secs, sig / secs, del ? 100.0 * fil / del : 0.0, del ? 100.0 * idle / del : 0.0,
                       del ? 100.0 * work / del : 0.0, msOf(ticks) / secs);
    for (int i = 0; i < n && i < 5 && len < (int)sizeof g_summary - 80; i++) {
        const es::Event &e = g_es->e[top[i]];
        const char *name = base ? *(const char *const *)(base + top[i] * 16) : nullptr;
        len += snprintf(g_summary + len, sizeof g_summary - len, " %s %.0f/s (%.0f%% idle)", name ? name : "?",
                        e.c.deliveries / secs, e.c.deliveries ? 100.0 * e.c.idle / e.c.deliveries : 0.0);
    }
    g_hasSummary = true;
}

void statsOn(bool on) {
    if (on == g_eventStatsOn) return;
    if (on) {
        if (!g_es) g_es = new es::State();
        g_es->clear();
        // The precall counter first: a delivery must never be counted without it.
        if (!g_precallHooked) {
            const uint8_t *p = (const uint8_t *)ADDR_PRECALL;
            if (memcmp(p, k_precall, sizeof k_precall) != 0 && p[0] != 0xE9) {
                LOG("eventstats: luaD_precall 0x6F6050 has unexpected bytes; not measured");
                return;
            }
        }
        if (!hook_set_enabled(ADDR_PRECALL, (void *)&dp_es_precall_thunk, &dp_es_precall_orig, true, "luaD_precall")) {
            LOG("eventstats: luaD_precall detour failed; not measured");
            return;
        }
        g_precallHooked = true;
        g_sitesArgs = setSite(SITE_ARGS, RUNNER_ARGS, &dp_es_args_thunk, &g_origArgs, true, "event with arguments");
        // Argument-less events are named by the 0x703E50 detour (perf_rostercoalesce.cpp).
        g_sitesNoarg = rosterEnsureDetour() &&
                       setSite(SITE_NOARG, RUNNER_NOARG, &dp_es_noarg_thunk, &g_origNoarg, true, "event without arguments");
        resolveIds();
        dp_es_precalls = 0;
        g_esStart = timing::now();
        g_hasSummary = false;
        g_eventStatsOn = true;
        // Coalesced drops are not signals; the 0x703F50 detour counts what passes, so it
        // has to exist while measuring (it passes everything when no class is on).
        createDetour();
        LOG("eventstats: measuring");
    } else {
        // Deliveries in progress still return through the stubs, which call the saved targets.
        if (g_sitesArgs) setSite(SITE_ARGS, RUNNER_ARGS, &dp_es_args_thunk, &g_origArgs, false, "event with arguments");
        if (g_sitesNoarg) setSite(SITE_NOARG, RUNNER_NOARG, &dp_es_noarg_thunk, &g_origNoarg, false, "event without arguments");
        hook_set_enabled(ADDR_PRECALL, (void *)&dp_es_precall_thunk, &dp_es_precall_orig, false, "luaD_precall");
        g_eventStatsOn = false;
        g_esStop = timing::now();
        report();
    }
}

using lua::setField;

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    setField(L, 1, "installed", g_installed ? 1 : 0);
    for (int c = 0; c < ec::NCLASS; c++) {
        const char *n = ec::className(c);
        setField(L, 1, n, g_classOn[c] ? 1 : 0);
        char k[32];
        const ec::ClassStats z = {};
        const ec::ClassStats &s = g_ec ? g_ec->st[c] : z;
        snprintf(k, sizeof k, "%sPassed", n), setField(L, 1, k, s.passed);
        snprintf(k, sizeof k, "%sDropped", n), setField(L, 1, k, s.dropped);
        snprintf(k, sizeof k, "%sTrailing", n), setField(L, 1, k, s.trailing);
        snprintf(k, sizeof k, "%sSkipped", n), setField(L, 1, k, s.skipped);
    }
    return 1;
}

int classByName(const char *s) {
    for (int c = 0; c < ec::NCLASS && s; c++)
        if (strcmp(s, ec::className(c)) == 0) return c;
    return -1;
}

int __fastcall luaCoalesce(lua_State L) {
    int c = lua::gettop(L) >= 1 && lua::isstring(L, 1) ? classByName(lua::tostring(L, 1)) : -1;
    if (c < 0) {
        lua::pushnil(L);
        return 1;
    }
    if (lua::gettop(L) >= 2) eventCoalesceSet(c, lua::argOn(L, 2));
    lua::pushnumber(L, eventCoalesceGet(c));
    return 1;
}

int __fastcall luaEventStats(lua_State L) {
    if (lua::gettop(L) >= 1) {
        bool on = lua::argOn(L, 1);
        if (on) g_hasSummary = false;
        g_esWant = on ? 1 : 0;
        lua::pushnumber(L, 1);
        return 1;
    }
    if (g_eventStatsOn || g_esWant == 1) lua::pushnumber(L, 1);
    else if (g_hasSummary) lua::pushstring(L, g_summary);
    else lua::pushnil(L);
    return 1;
}

} // namespace

void eventStatsSignal(uint32_t id) {
    if (g_eventStatsOn && g_es && timing::threadId() == g_tid) g_es->signal(id);
}

bool installEventCoalesce() {
    static const char *const keys[ec::NCLASS] = {"coalesce_aura", "coalesce_health", "coalesce_power", "coalesce_bags"};
    bool any = false;
    for (int c = 0; c < ec::NCLASS; c++) {
        g_classOn[c] = config_int(keys[c], 0) != 0;
        any |= g_classOn[c];
    }
    if (any)
        LOG("eventcoalesce: on (aura %d, health %d, power %d, bags %d; installed at the second rendered frame)",
            g_classOn[0], g_classOn[1], g_classOn[2], g_classOn[3]);
    return any;
}

int eventCoalesceGet(int cls) { return cls >= 0 && cls < ec::NCLASS && g_classOn[cls] ? 1 : 0; }

bool eventCoalesceSet(int cls, bool on) {
    if (cls < 0 || cls >= ec::NCLASS) return false;
    if (on && g_failed) return false;
    g_classOn[cls] = on;
    // Off: held-back keys are still sent at the next frame end. On before frame 2:
    // the detour is created there.
    if (on && g_frames >= 2) {
        resolveIds();
        if (!createDetour()) {
            g_classOn[cls] = false;
            return false;
        }
    }
    LOG("eventcoalesce: %s %s", ec::className(cls), on ? "on" : "off");
    return true;
}

// SceneEnd, before the client's (after rosterOnSceneEnd).
void eventCoalesceOnSceneEnd() {
    if (!g_tid) g_tid = timing::threadId();
    if (timing::threadId() != g_tid) return;
    if (g_frames < 2) g_frames++;
    if (g_frames >= 2) {
        if (anyClassOn() && !g_installed && !g_failed) {
            resolveIds();
            if (!createDetour())
                for (bool &b : g_classOn) b = false;
        }
        int w = g_esWant;
        if (w >= 0) {
            g_esWant = -1;
            statsOn(w == 1);
        }
    }
    if (!g_installed || !g_ec) return;
    const int64_t t0 = fstats::begin();
    // Held-back events are sent even if their class was just switched off.
    int n = ec::flush(
        *g_ec, GetTickCount(),
        [](const ec::Key &k) {
            if (k.isstr) ((SignalFn)ADDR_SIGNAL)(k.id, k.fmt, k.str);
            else ((SignalFn)ADDR_SIGNAL)(k.id, k.fmt, k.num);
        },
        [](uint32_t id) { return classOf(id); });
    if (n) fstats::add(fstats::EVENT_COALESCED, 0, n, t0);
}

void eventCoalesceNewState() {
    if (g_eventStatsOn) g_esWant = 0; // a /reload: stop at the next frame end, figures to the log
}

void registerEventCoalesceLua() {
    lua::registerFunction("DucielPerf_GetEventCoalesceStats", &luaStats);
    lua::registerFunction("DucielPerf_EventCoalesce", &luaCoalesce);
    lua::registerFunction("DucielPerf_EventStats", &luaEventStats);
}

} // namespace perf

// --- Called from the thunks -----------------------------------------------------------
using namespace perf;

extern "C" int __cdecl dp_ec_decide(const uint32_t *args) {
    const uint32_t id = args[0];
    if (timing::threadId() != g_tid) return 1;
    const int cls = classOf(id);
    if (cls >= 0 && g_classOn[cls] && g_ec) {
        const char *fmt = (const char *)(uintptr_t)args[1];
        // arg1: a string pointer for "%s", an int for "%d" (onSignal checks the format first).
        if (!eventcoalesce::onSignal(*g_ec, id, cls, fmt, (const char *)(uintptr_t)args[2], (int32_t)args[2],
                                     GetTickCount())) {
            fstats::add(fstats::EVENT_COALESCED, 1);
            return 0;
        }
    }
    if (g_eventStatsOn && g_es) g_es->signal(id);
    return 1;
}

extern "C" uint32_t __cdecl dp_es_args(uint32_t frame, uint32_t ref, const char *fmt, void *va, uint32_t ebp) {
    const uintptr_t orig = g_origArgs ? g_origArgs : RUNNER_ARGS;
    if (!g_eventStatsOn || !g_es) return ((RunnerFn)orig)(frame, ref, fmt, va);
    // The caller is 0x703F50's loop: its frame holds the id and the format it was given.
    uint32_t id = 0xFFFFFFFFu;
    if (ebp >= 0x10000 && *(const char *const *)(uintptr_t)(ebp + 12) == fmt) id = *(const uint32_t *)(uintptr_t)(ebp + 8);
    const char *owner = ref ? *(const char *const *)(uintptr_t)(ref + 4) : nullptr;
    const uint32_t c0 = dp_es_precalls;
    const int64_t t0 = timing::now();
    const uint32_t r = ((RunnerFn)orig)(frame, ref, fmt, va);
    g_es->delivery(id, owner, dp_es_precalls - c0, timing::now() - t0);
    return r;
}

extern "C" uint32_t __cdecl dp_es_noarg(uint32_t frame, uint32_t ref) {
    const uintptr_t orig = g_origNoarg ? g_origNoarg : RUNNER_NOARG;
    if (!g_eventStatsOn || !g_es) return ((Runner0Fn)orig)(frame, 0, ref);
    const char *owner = ref ? *(const char *const *)(uintptr_t)(ref + 4) : nullptr;
    const uint32_t c0 = dp_es_precalls;
    const int64_t t0 = timing::now();
    const uint32_t r = ((Runner0Fn)orig)(frame, 0, ref);
    g_es->delivery(g_signal0Id, owner, dp_es_precalls - c0, timing::now() - t0);
    return r;
}
