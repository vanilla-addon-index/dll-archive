// Test for roster event coalescing (src/modules/rostercoalesce_core.h): which
// signals are dispatched at once, which are dropped, and what the end of the
// frame sends again.
#include <stdio.h>
#include <string>
#include <vector>

#include "../src/modules/rostercoalesce_core.h"

using namespace rostercoalesce;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// A tiny "client": signal() goes through onSignal like the detour; the
// dispatched events are recorded in order.
struct Client {
    State s;
    std::vector<uint32_t> got;
    uint32_t now = 1000;
    void signal(uint32_t id) {
        if (onSignal(s, id, now)) got.push_back(id);
    }
    int endFrame() {
        return flush(s, now, [&](uint32_t id) { got.push_back(id); });
    }
    std::string str() const {
        std::string r;
        for (uint32_t id : got) {
            if (!r.empty()) r += ",";
            switch (id) {
            case EV_PARTY_MEMBERS_CHANGED: r += "PMC"; break;
            case EV_RAID_ROSTER_UPDATE: r += "RRU"; break;
            case EV_PARTY_LEADER_CHANGED: r += "PLC"; break;
            case EV_PARTY_LOOT_METHOD_CHANGED: r += "PLMC"; break;
            default: r += std::to_string(id);
            }
        }
        return r;
    }
};

int main() {
    printf("test_rostercoalesce\n");
    check("ids: names table 0xBE1198 (PMC 0xBE1500, RRU 0xBE1964)",
          0xBE1198 + 4 * EV_PARTY_MEMBERS_CHANGED == 0xBE1500 && 0xBE1198 + 4 * EV_RAID_ROSTER_UPDATE == 0xBE1964 &&
              0xBE1198 + 4 * EV_PARTY_LEADER_CHANGED == 0xBE1504 &&
              0xBE1198 + 4 * EV_PARTY_LOOT_METHOD_CHANGED == 0xBE1510);

    {
        Client c;
        c.endFrame(); // first frame end seen: frame tick known
        c.signal(EV_PARTY_MEMBERS_CHANGED);
        check("single signal: dispatched at once", c.str() == "PMC");
        check("single signal: nothing at frame end", c.endFrame() == 0 && c.str() == "PMC");
        c.signal(EV_PARTY_MEMBERS_CHANGED);
        check("next frame: dispatched at once again", c.str() == "PMC,PMC");
    }
    {
        // The big pull: 80 group updates in one frame, each firing PMC, RRU, PLC, PLMC.
        Client c;
        c.endFrame();
        for (int i = 0; i < 80; i++) {
            c.signal(EV_PARTY_MEMBERS_CHANGED);
            c.signal(EV_RAID_ROSTER_UPDATE);
            c.signal(EV_PARTY_LEADER_CHANGED);
            c.signal(EV_PARTY_LOOT_METHOD_CHANGED);
        }
        check("storm: one dispatch per event during the frame", c.str() == "PMC,RRU,PLC,PLMC");
        check("storm: 316 dropped", c.s.dropped == 316 && c.s.passed == 4);
        check("storm: frame end sends each once", c.endFrame() == 4);
        check("storm: trailing order = first-drop order", c.str() == "PMC,RRU,PLC,PLMC,PMC,RRU,PLC,PLMC");
        check("storm: next frame end sends nothing", c.endFrame() == 0 && c.s.trailing == 4);
    }
    {
        // Other events are never touched, even in a storm.
        Client c;
        c.endFrame();
        for (int i = 0; i < 3; i++) c.signal(308); // QUEST_LOG_UPDATE
        c.signal(0xDC);                            // PARTY_MEMBER_ENABLE (has an argument; other dispatcher anyway)
        c.signal(0xDC);
        check("other events: all dispatched", c.str() == "308,308,308,220,220" && c.s.dropped == 0);
    }
    {
        // Trailing order follows the first drop, not the first dispatch.
        Client c;
        c.endFrame();
        c.signal(EV_PARTY_MEMBERS_CHANGED);
        c.signal(EV_RAID_ROSTER_UPDATE);
        c.signal(EV_RAID_ROSTER_UPDATE); // RRU dropped first
        c.signal(EV_PARTY_MEMBERS_CHANGED);
        c.endFrame();
        check("trailing order: RRU then PMC", c.str() == "PMC,RRU,RRU,PMC");
    }
    {
        // A handler raising the same event during the end-of-frame dispatch: goes through.
        Client c;
        c.endFrame();
        c.signal(EV_PARTY_MEMBERS_CHANGED);
        c.signal(EV_PARTY_MEMBERS_CHANGED);
        int n = flush(c.s, c.now, [&](uint32_t id) {
            c.got.push_back(id);
            c.signal(EV_PARTY_MEMBERS_CHANGED); // re-entrant
        });
        check("re-entrant signal during flush: dispatched", n == 1 && c.str() == "PMC,PMC,PMC");
        check("re-entrant signal during flush: not left pending", c.s.npending == 0 && c.endFrame() == 0);
    }
    {
        // No frame end for STALE_MS: the next signal starts a new frame.
        Client c;
        c.endFrame();
        c.signal(EV_RAID_ROSTER_UPDATE);
        c.signal(EV_RAID_ROSTER_UPDATE); // pending
        c.now += STALE_MS - 1;
        c.signal(EV_RAID_ROSTER_UPDATE); // still the same frame: dropped
        check("before STALE_MS: dropped", c.str() == "RRU" && c.s.dropped == 2);
        c.now += 1;
        c.signal(EV_RAID_ROSTER_UPDATE); // new frame: dispatched, supersedes the pending one
        check("after STALE_MS: dispatched", c.str() == "RRU,RRU");
        check("after STALE_MS: pending one dropped (superseded)", c.s.npending == 0 && c.endFrame() == 0);
    }
    {
        // Before the first frame end (frame tick unknown): plain per-frame rule, no stale check.
        Client c;
        c.signal(EV_PARTY_LEADER_CHANGED);
        c.now += 5000;
        c.signal(EV_PARTY_LEADER_CHANGED);
        check("before the first frame end: second dropped", c.str() == "PLC" && c.s.npending == 1);
        c.endFrame();
        check("before the first frame end: sent at frame end", c.str() == "PLC,PLC");
    }
    printf(g_failures ? "test_rostercoalesce: %d FAILED\n" : "test_rostercoalesce: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
