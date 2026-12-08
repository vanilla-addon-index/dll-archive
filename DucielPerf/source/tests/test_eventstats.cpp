// Test for the event delivery tally (src/modules/eventstats_core.h).
#include <stdio.h>
#include <string.h>

#include "../src/modules/eventstats_core.h"

using namespace eventstats;

static int g_failures;

static void check(const char *what, bool ok) {
    printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

int main() {
    printf("test_eventstats\n");
    static State s;
    s.clear();
    static const char pfUI[] = "pfUI", bw[] = "BigWigs";
    // UNIT_HEALTH (16): 3 signals; pfUI frames: 2 filtered, 5 idle, 1 worked; BigWigs 1 worked; Blizzard 1 idle.
    for (int i = 0; i < 3; i++) s.signal(16);
    s.delivery(16, pfUI, 0, 1);
    s.delivery(16, pfUI, 0, 1);
    for (int i = 0; i < 5; i++) s.delivery(16, pfUI, 1, 2);
    s.delivery(16, pfUI, 7, 100);
    s.delivery(16, bw, 3, 50);
    s.delivery(16, nullptr, 1, 2);
    // UNIT_AURA (41): fewer deliveries.
    s.signal(41);
    s.delivery(41, pfUI, 2, 10);
    const Event &h = s.e[16];
    check("signals", h.signals == 3 && s.e[41].signals == 1);
    check("split: filtered / idle / worked", h.c.deliveries == 10 && h.c.filtered == 2 && h.c.idle == 6 && h.c.worked == 2);
    check("time: all and worked", h.c.ticks == 2 + 12 + 100 + 50 && h.c.workedTicks == 150);
    int top[4];
    check("top events by deliveries", s.top(top, 4) == 2 && top[0] == 16 && top[1] == 41);
    int tp[4];
    int n = s.topPairs(16, tp, 4);
    check("pairs of UNIT_HEALTH: 3 owners, pfUI first", n == 3 && strcmp(s.p[tp[0]].owner, "pfUI") == 0 &&
                                                          s.p[tp[0]].c.deliveries == 8 && s.p[tp[0]].c.idle == 5);
    bool blizz = false;
    for (int i = 0; i < n; i++) blizz |= strcmp(s.p[tp[i]].owner, "(Blizzard UI)") == 0;
    check("null owner shown as the Blizzard UI", blizz);
    s.delivery(5000, pfUI, 1, 1);
    s.signal(5000);
    check("ids out of range: counted apart", s.badIds == 2);
    // top() keeps the n largest in order.
    State *t = new State();
    t->clear();
    for (int id = 0; id < 50; id++)
        for (int k = 0; k < id; k++) t->delivery((uint32_t)id, pfUI, 1, 1);
    int t5[5];
    check("top 5 of 50", t->top(t5, 5) == 5 && t5[0] == 49 && t5[4] == 45);
    delete t;
    printf(g_failures ? "test_eventstats: %d FAILED\n" : "test_eventstats: all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
