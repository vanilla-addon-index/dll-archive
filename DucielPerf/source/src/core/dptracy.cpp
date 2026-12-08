// Tracy timeline (see dptracy.h). Compiled to nothing without DP_TRACY.
#include "dptracy.h"

#ifdef DP_TRACY

#include <stdio.h>
#include <tracy/TracyC.h>

#include "core.h"
#include "../modules/sitetimer.h"

namespace {

bool g_started; // Tracy client running (main thread only)

// One source location per site timer slot. Tracy keeps the pointer and reads
// the strings from its own thread when the zone is first sent, so they stay
// put for the life of the process. name: from setName (the /dperf wr name),
// else the address; function: the callee's address, from the first target.
___tracy_source_location_data g_loc[sitetimer::SLOTS];
char g_addr[sitetimer::SLOTS][24];

// Counter zones (fstats::begin(Counter)): one source location per counter id,
// and their own stack of open zones.
constexpr int COUNTERS = 128;
___tracy_source_location_data g_cloc[COUNTERS];
struct Open {
    TracyCZoneCtx ctx;
    int id;
    int64_t t0;
};
Open g_open[64];
int g_open_n;

// Parallel to the site timer's shadow stack: same pushes, same pops (both on
// the main thread). An entry is inactive when Tracy was not running yet.
TracyCZoneCtx g_stack[sitetimer::DEPTH];
int g_depth;

} // namespace

namespace dptracy {

bool g_on;

void init() {
    g_on = config_int("tracy", 0) != 0;
    if (g_on) LOG("tracy: on (Tracy 0.15.0 client, starts at the first frame, localhost:8086, on demand)");
}

void siteTarget(int slot, uintptr_t target) {
    if (!g_on || slot < 0 || slot >= sitetimer::SLOTS || !target || g_addr[slot][0]) return;
    // The callee's address: the docs name each site by it (wrDoodadShadow = 0x6D78F0).
    snprintf(g_addr[slot], sizeof g_addr[slot], "0x%06X", (unsigned)target);
    g_loc[slot].function = g_addr[slot];
    g_loc[slot].file = "sitetimer.cpp";
    g_loc[slot].line = (uint32_t)slot;
    if (!g_loc[slot].name) g_loc[slot].name = g_addr[slot];
}

void siteName(int slot, const char *name) {
    if (!g_on || slot < 0 || slot >= sitetimer::SLOTS || !name) return;
    g_loc[slot].name = name;
}

void counterBegin(int id, const char *name, int64_t t0) {
    if (!g_started || id < 0 || id >= COUNTERS || g_open_n >= (int)(sizeof g_open / sizeof g_open[0])) return;
    ___tracy_source_location_data &l = g_cloc[id];
    if (!l.name) {
        l.name = name ? name : "counter";
        l.function = "fstats";
        l.file = "framestats.cpp";
        l.line = (uint32_t)id;
    }
    Open &o = g_open[g_open_n++];
    o.ctx = ___tracy_emit_zone_begin(&l, 1);
    o.id = id;
    o.t0 = t0;
}

void counterEnd(int id, int64_t t0) {
    if (g_open_n <= 0) return;
    const Open &o = g_open[g_open_n - 1];
    if (o.id != id || o.t0 != t0) return;
    g_open_n--;
    if (o.ctx.active) ___tracy_emit_zone_end(o.ctx);
}

// Both run inside the site timer's thunks: integer code only (the callee's
// x87 result may be in st0 when zoneEnd runs). The Tracy calls write a queue
// item with a QueryPerformanceCounter time (TRACY_TIMER_QPC).
void zoneBegin(int slot) {
    if (g_depth >= sitetimer::DEPTH) return;
    TracyCZoneCtx &c = g_stack[g_depth++];
    if (g_started && slot >= 0 && slot < sitetimer::SLOTS && g_loc[slot].function)
        c = ___tracy_emit_zone_begin(&g_loc[slot], 1);
    else
        c.active = 0;
}

void zoneEnd() {
    if (g_depth <= 0) return;
    const TracyCZoneCtx c = g_stack[--g_depth];
    if (c.active) ___tracy_emit_zone_end(c);
}

int counterDepth() { return g_open_n; }

void frameMark() {
    if (!g_started) {
        g_started = true;
        ___tracy_startup_profiler();
        ___tracy_set_thread_name("WoW main");
        LOG("tracy: client started");
    }
    ___tracy_emit_frame_mark(nullptr);
}

} // namespace dptracy

#endif // DP_TRACY
