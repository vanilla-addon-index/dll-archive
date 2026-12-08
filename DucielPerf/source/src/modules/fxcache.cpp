// Ground effect query cache (fxcache_core.h, docs/m2-draw.md): a detour on the client's
// world query 0x6723B0 that answers the calls of 0x6D7480 (the type 1 M2
// callback's ground effects, flags 0x200122) from a copy of an
// earlier answer for the same box, while the map object list is unchanged and
// the copy is younger than fxcache_ms.
//
//   fxcache=0  off (default): no hook
//   fxcache=1  on: hits skip the query
//   fxcache=2  check: the query always runs; every would-be hit is compared
//              with the fresh answer (same batches, same triangles bit for bit)
//              and counted as stale when it differs
//   fxcache_ms=250  age limit of an entry
//
// Counters to Logs\ducielperf.log at every new Lua state and after each
// benchmark run. Main thread only (the M2 draw pass).
#include "fxcache.h"

#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "../core/core.h"
#include "../core/timing.h"
#include "fxcache_core.h"

namespace fxcache {

namespace {

constexpr uintptr_t ADDR_QUERY = 0x6723B0;
// 0x6723B0 has two callers: 0x6D7480 (flags 0x200122, the one cached) and 0x68F6FC (0xF0000).
// The flags, not the return address, pick the calls: the wr_m2 site timer at 0x6D74B5 calls
// through a thunk.
constexpr uint32_t FLAGS_6D7480 = 0x200122;
constexpr uintptr_t G_TABLE = 0xC62550, G_COUNT = 0xC5A474;
constexpr uintptr_t G_OBJ_HEAD = 0xCA7DA4, G_OBJ_LINK = 0xCA7D9C;
const uint8_t k_query_bytes[14] = {0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x50, 0xE8, 0x04, 0xAF, 0x03, 0x00, 0x5D, 0xC2};

typedef uint32_t(__fastcall *QueryFn)(const uint8_t *box, void *out, uint32_t flags);
QueryFn g_orig;
volatile int g_mode;
bool g_hookable;
int64_t g_max_age;

constexpr int SLOTS = 32;
Entry g_e[SLOTS];
Stats g_st;

// Boxes seen recently without an entry (hash and time).
struct Seen {
    uint32_t hash;
    int64_t stamp;
};
constexpr uint32_t SEEN = 64;
Seen g_seen[SEEN];
uint32_t g_seen_next;

uint32_t keyHash(const Key &k) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 24; i++) h = (h ^ k.box[i]) * 16777619u;
    return (h ^ k.flags) * 16777619u;
}

Entry *find(const Key &k) {
    for (Entry &e : g_e)
        if (e.valid && e.key == k) return &e;
    return nullptr;
}

Entry *slotFor(const Key &k) {
    Entry *e = find(k);
    if (e) return e;
    Entry *old = &g_e[0];
    for (Entry &x : g_e) {
        if (!x.valid) return &x;
        if (x.stamp < old->stamp) old = &x;
    }
    return old;
}

void remember(const Key &k, uint32_t world, int64_t now, uint32_t ret) {
    const uint8_t *table = (const uint8_t *)G_TABLE;
    const uint32_t n = *(const uint32_t *)G_COUNT;
    const uint32_t need = n ? bytesNeeded(table, n) : 0;
    if (n && !need) {
        g_st.tooBig++;
        return;
    }
    Entry *e = slotFor(k);
    if (need > e->cap) {
        uint8_t *p = (uint8_t *)realloc(e->data, need);
        if (!p) {
            e->valid = false;
            return;
        }
        e->data = p, e->cap = need;
    }
    e->key = k, e->world = world, e->stamp = now, e->ret = ret;
    store(*e, table, n);
    e->valid = true;
    g_st.stores++;
}

uint32_t __fastcall detour(const uint8_t *box, void *out, uint32_t flags) {
    const int mode = g_mode;
    if (!mode || flags != FLAGS_6D7480)
        return g_orig(box, out, flags);
    g_st.calls++;
    Key k;
    memcpy(k.box, box, 24);
    k.flags = flags;
    const int64_t now = timing::now();
    const uint32_t world = worldSignature(*(const uint32_t *)G_OBJ_HEAD, *(const uint32_t *)G_OBJ_LINK, nullptr);
    Entry *e = find(k);
    if (e && now - e->stamp > g_max_age) g_st.expired++, e->valid = false, e = nullptr;
    if (e && e->world != world) g_st.worldChanges++, e->valid = false, e = nullptr;
    if (e && mode == 1) {
        g_st.hits++;
        load(*e, (uint8_t *)G_TABLE, (uint32_t *)G_COUNT);
        return e->ret;
    }
    const uint32_t ret = g_orig(box, out, flags);
    if (e) { // check mode: what a hit would have given
        g_st.hits++, g_st.checks++;
        if (!same(*e, (const uint8_t *)G_TABLE, *(const uint32_t *)G_COUNT) || (e->ret & 0xFF) != (ret & 0xFF)) {
            g_st.stale++;
            remember(k, world, now, ret);
        }
        return ret;
    }
    g_st.misses++;
    // Copy only a box seen before (most effects move: their boxes never come back).
    const uint32_t h = keyHash(k);
    bool seen = false;
    for (Seen &s : g_seen)
        if (s.hash == h && now - s.stamp <= g_max_age) seen = true;
    if (seen) remember(k, world, now, ret);
    else g_seen[g_seen_next++ % SEEN] = {h, now};
    return ret;
}

} // namespace

void install() {
    g_max_age = timing::freq() * config_int("fxcache_ms", 250) / 1000;
    g_hookable = !memcmp((const void *)ADDR_QUERY, k_query_bytes, sizeof k_query_bytes) &&
                 *(const uint8_t *)0x6D74B5 == 0xE8;
    if (!g_hookable) {
        LOG("fxcache: 0x6723B0 has unexpected bytes (another DLL?), not available");
        return;
    }
    const int m = config_int("fxcache", 0);
    if (m < 1 || m > 2) return; // no hook until switched on
    if (!hook_create(ADDR_QUERY, (void *)&detour, (void **)&g_orig, "fxcache_query")) return;
    g_mode = m; // the hook goes live with the others (hooks_enable_all)
    LOG("fxcache: %s", m == 1 ? "on" : "check");
}

int mode() { return g_mode; }

bool setMode(int m) {
    if (!g_hookable || m < 0 || m > 2) return false;
    if (m == g_mode) return true;
    if (m && !g_mode) {
        for (Entry &e : g_e) e.valid = false; // the world may have changed while off
        g_mode = m;
        if (!hook_set_enabled(ADDR_QUERY, (void *)&detour, (void **)&g_orig, true, "fxcache_query")) {
            g_mode = 0;
            return false;
        }
    } else if (!m) {
        g_mode = 0; // calls already in the detour go to the client's function
        hook_set_enabled(ADDR_QUERY, (void *)&detour, (void **)&g_orig, false, "fxcache_query");
    } else {
        g_mode = m;
    }
    LOG("fxcache: %s", m == 0 ? "off" : m == 1 ? "on" : "check");
    return true;
}

void logStats(const char *why) {
    if (!g_st.calls) return;
    LOG("fxcache (%s, %s): %u queries, %u hits (%.1f%%), %u misses, %u stored, %u too large, %u expired, %u world "
        "changes, %u checked, %u STALE",
        why, g_mode == 1 ? "on" : g_mode == 2 ? "check" : "off", g_st.calls, g_st.hits,
        100.0 * g_st.hits / g_st.calls, g_st.misses, g_st.stores, g_st.tooBig, g_st.expired, g_st.worldChanges,
        g_st.checks, g_st.stale);
}

} // namespace fxcache
