// Event delivery measurement (1.0, /dperf events; pure logic, tested by
// tests/test_eventstats.cpp). Used by perf_eventcoalesce.cpp.
//
// For each event: how many times the client signalled it, how many frames it was
// delivered to, and what each delivery did:
//   filtered  the frame's OnEvent never ran: a script-runner hook swallowed it
//             (ClassicAPI's RegisterUnitEvent / RegisterGUIDEvent filter sits in
//             its detour of the runner 0x702710)
//   idle      the handler ran but called no function at all (it compared
//             `event` / `arg1` and returned)
//   worked    the handler called at least one function (Lua or C)
// The split comes from luaD_precall (0x6F6050), counted while measuring: the
// handler's own call is one, so 0 = filtered, 1 = idle, more = worked. A handler
// that calls a function only to decide it has nothing to do (UnitIsUnit(arg1,
// unit)) counts as worked: "idle" is a lower bound of the wasted deliveries.
//
// The same counts per (event, addon owning the handler), so the report can say
// "pfUI: UNIT_HEALTH 900 deliveries, 850 idle".
#pragma once

#include <stdint.h>
#include <string.h>

namespace eventstats {

constexpr int EVENTS = 1024; // event ids (the client has ~540; SuperWoW adds some)
constexpr int PAIRS = 1024;  // (event, owner) pairs (power of two)
constexpr int OWNER = 40;

struct Counts {
    uint32_t deliveries, filtered, idle, worked;
    int64_t ticks;       // time of all deliveries
    int64_t workedTicks; // of them, the deliveries that worked
    void add(uint32_t calls, int64_t t) {
        deliveries++;
        ticks += t;
        if (calls == 0) filtered++;
        else if (calls == 1) idle++;
        else worked++, workedTicks += t;
    }
};

struct Event {
    uint32_t signals; // dispatcher calls (0x703E50 / 0x703F50), coalesced ones excluded
    Counts c;
};

struct Pair {
    uint32_t id;
    const char *ownerKey; // the script record's owner pointer (stable: client / addon name string)
    char owner[OWNER];
    bool used;
    Counts c;
};

struct State {
    Event e[EVENTS];
    Pair p[PAIRS];
    uint32_t pairsFull;
    uint32_t badIds;
    void clear() { memset(this, 0, sizeof *this); }

    void signal(uint32_t id) {
        if (id < (uint32_t)EVENTS) e[id].signals++;
        else badIds++;
    }

    // One delivery of event `id` to a frame whose handler belongs to `owner`
    // (null: the Blizzard UI). `calls` = luaD_precall calls during it.
    void delivery(uint32_t id, const char *owner, uint32_t calls, int64_t t) {
        if (id >= (uint32_t)EVENTS) {
            badIds++;
            return;
        }
        e[id].c.add(calls, t);
        uint32_t h = (id * 2654435761u) ^ (uint32_t)(((uintptr_t)owner >> 2) * 40503u);
        for (int k = 0; k < 16; k++) {
            Pair &q = p[(h + (uint32_t)k) & (PAIRS - 1)];
            if (!q.used) {
                q.used = true;
                q.id = id;
                q.ownerKey = owner;
                if (owner) {
                    strncpy(q.owner, owner, OWNER - 1);
                    q.owner[OWNER - 1] = 0;
                } else {
                    strcpy(q.owner, "(Blizzard UI)");
                }
                q.c.add(calls, t);
                return;
            }
            if (q.id == id && q.ownerKey == owner) {
                q.c.add(calls, t);
                return;
            }
        }
        pairsFull++;
    }

    // The `n` events with the most deliveries (ids into out), most first.
    int top(int *out, int n) const {
        int k = 0;
        for (int i = 0; i < EVENTS; i++) {
            if (!e[i].c.deliveries && !e[i].signals) continue;
            int j = k < n ? k++ : n;
            if (j == n && e[out[n - 1]].c.deliveries >= e[i].c.deliveries) continue;
            if (j == n) j = n - 1;
            while (j > 0 && e[out[j - 1]].c.deliveries < e[i].c.deliveries) out[j] = out[j - 1], j--;
            out[j] = i;
        }
        return k;
    }

    // The `n` pairs of event `id` with the most deliveries.
    int topPairs(uint32_t id, int *out, int n) const {
        int k = 0;
        for (int i = 0; i < PAIRS; i++) {
            if (!p[i].used || p[i].id != id) continue;
            int j = k < n ? k++ : n;
            if (j == n && p[out[n - 1]].c.deliveries >= p[i].c.deliveries) continue;
            if (j == n) j = n - 1;
            while (j > 0 && p[out[j - 1]].c.deliveries < p[i].c.deliveries) out[j] = out[j - 1], j--;
            out[j] = i;
        }
        return k;
    }
};

} // namespace eventstats
