// Test for the area callbacks' bookkeeping (src/modules/areacb_core.h, 1.3): what each
// subscriber is told, with functions that subscribe, leave or change their filter in the
// middle of a delivery, then random sequences checked against a plain model.
#include <stdio.h>
#include <stdlib.h>

#include <functional>
#include <map>
#include <string>

#include "../src/modules/areacb_core.h"

using namespace areacb;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static Area area(uint64_t guid, uint32_t spell, float x = 0) {
    Area a = {};
    a.guid = guid, a.caster = 7, a.spell = spell, a.radius = 8, a.x = x;
    return a;
}
static void scan(Tracker &t, std::initializer_list<Area> as) {
    t.beginScan();
    for (const Area &a : as) t.found(a);
    t.endScan();
}
// "1+20:5 " = subscriber 1 is told of area 20 (spell 5); - for a remove.
static std::string run(Tracker &t, std::function<bool(const Event &)> f = nullptr) {
    std::string s;
    t.deliver([&](const Event &e) {
        char b[64];
        snprintf(b, sizeof b, "%d%c%u:%u ", e.sub, e.add ? '+' : '-', (unsigned)e.area.guid, (unsigned)e.area.spell);
        s += b;
        return f ? f(e) : true;
    });
    return s;
}
static void expect(const char *what, const std::string &got, const char *want) {
    check(what, got == want);
    if (got != want) printf("      got \"%s\", want \"%s\"\n", got.c_str(), want);
}

static void randomRuns() {
    // Each subscriber's view, rebuilt from its events alone, must always match.
    bool ok = true;
    for (unsigned seed = 1; seed <= 300 && ok; seed++) {
        srand(seed);
        Tracker t;
        std::map<uint64_t, Area> world;
        std::map<int, std::map<uint64_t, uint32_t>> view; // sub -> guid -> spell
        std::map<int, std::vector<uint32_t>> filter;
        auto mutateSubs = [&]() {
            const int r = rand() % 3;
            std::vector<uint32_t> f;
            for (uint32_t s = 1; s <= 4; s++)
                if (rand() % 2) f.push_back(s);
            if (r == 0 && view.size() < 4) {
                const int id = t.subscribe(&f);
                view[id], filter[id] = f;
            } else if (!view.empty()) {
                auto it = view.begin();
                std::advance(it, rand() % (int)view.size());
                const int id = it->first;
                if (r == 1) t.setFilter(id, &f), filter[id] = f;
                else t.unsubscribe(id), filter.erase(id), view.erase(it);
            }
        };
        auto onEvent = [&](const Event &e) {
            if (!view.count(e.sub)) ok = false; // told after it left
            auto &v = view[e.sub];
            if (e.add) {
                if (v.count(e.area.guid)) ok = false; // two adds
                v[e.area.guid] = e.area.spell;
            } else if (!v.erase(e.area.guid))
                ok = false; // a remove of something never told
            if (rand() % 8 == 0) mutateSubs();
            return true;
        };
        for (int step = 0; step < 200 && ok; step++) {
            for (int k = rand() % 4; k > 0; k--) {
                const uint64_t g = 1 + (uint64_t)(rand() % 6);
                switch (rand() % 5) {
                case 0: case 1:
                    if (!world.count(g)) world[g] = area(g, 1 + (uint32_t)(rand() % 4), (float)(rand() % 3));
                    break;
                case 2: world.erase(g), t.destroyed(g); break;
                case 3: world.erase(g); break; // a removal no detour saw
                case 4:
                    if (rand() % 10 == 0) world.clear(), t.worldLost();
                }
            }
            if (rand() % 3 == 0) mutateSubs();
            t.beginScan();
            for (auto &w : world) t.found(w.second);
            t.endScan();
            for (int i = 0; t.pending() && i < 50; i++) t.deliver(onEvent);
            for (auto &v : view) {
                std::map<uint64_t, uint32_t> want;
                for (auto &w : world)
                    for (uint32_t s : filter[v.first])
                        if (s == w.second.spell) want[w.first] = s;
                if (!t.pending() && want != v.second) ok = false;
            }
        }
        if (!ok) printf("      seed %u\n", seed);
    }
    check("300 random sequences: every subscriber's view matches the world", ok);
}

int main() {
    printf("test_areacb\n");
    {
        Tracker t;
        const std::vector<uint32_t> rain = {9, 5}, none;
        const int a = t.subscribe(nullptr);
        scan(t, {area(20, 5), area(21, 6)});
        expect("areas already there are told at the first delivery", run(t), "1+20:5 1+21:6 ");
        check("nothing pending afterwards", !t.pending());
        t.subscribe(&rain);
        t.subscribe(&none);
        expect("a second subscriber hears only its spells, the first nothing", run(t), "2+20:5 ");
        scan(t, {area(20, 5), area(21, 6)});
        check("the same areas again: nothing to tell", !t.pending());
        scan(t, {area(21, 6)});
        expect("gone: each subscriber that knew it", run(t), "1-20:5 2-20:5 ");
        t.setFilter(a, &rain);
        expect("a filter that no longer lets it in", run(t), "1-21:6 ");
        t.setFilter(a, nullptr);
        expect("and back", run(t), "1+21:6 ");
        t.unsubscribe(a);
        scan(t, {});
        expect("a subscriber that left hears nothing", run(t), "");
    }
    {
        Tracker t;
        t.subscribe(nullptr);
        scan(t, {area(1, 5)});
        scan(t, {});
        expect("came and went before the delivery: nothing", run(t), "");
        scan(t, {area(1, 5)});
        run(t);
        t.destroyed(1);
        scan(t, {area(1, 5)});
        expect("GUID used again, same data, destroyed in between", run(t), "1-1:5 1+1:5 ");
        scan(t, {area(1, 6)});
        expect("GUID used again, another spell, no destroy seen", run(t), "1-1:5 1+1:6 ");
        scan(t, {area(1, 6, 3)});
        expect("the area moved", run(t), "1-1:6 1+1:6 ");
        t.worldLost();
        expect("world lost: every area ends", run(t), "1-1:6 ");
        scan(t, {area(1, 6)});
        run(t);
        t.reset();
        check("/reload: no subscriber, no area, nothing pending", !t.anySubscriber() && !t.areas() && !t.pending());
    }
    {
        Tracker t;
        const int a = t.subscribe(nullptr);
        t.subscribe(nullptr);
        scan(t, {area(1, 5), area(2, 5)});
        expect("the first leaves at its first call: not called again, the second is", run(t, [&](const Event &e) {
                   if (e.sub == a) t.unsubscribe(a);
                   return true;
               }), "1+1:5 2+1:5 2+2:5 ");
        bool once = false;
        scan(t, {area(1, 5), area(2, 5), area(3, 5)});
        expect("a subscriber added from a call: not in this delivery", run(t, [&](const Event &) {
                   if (!once) t.subscribe(nullptr), once = true;
                   return true;
               }), "2+3:5 ");
        check("but pending", t.pending());
        expect("told at the next one", run(t), "3+1:5 3+2:5 3+3:5 ");
        const std::vector<uint32_t> six = {6};
        scan(t, {});
        expect("a filter changed from a call drops what was planned", run(t, [&](const Event &e) {
                   if (e.sub == 2) t.setFilter(2, &six);
                   return true;
               }), "2-1:5 3-1:5 3-2:5 3-3:5 ");
        expect("which the next delivery puts right", run(t), "2-2:5 2-3:5 ");
        scan(t, {area(8, 6), area(9, 6)});
        expect("the Lua state gone in a call: stop", run(t, [&](const Event &) { t.reset(); return false; }), "2+8:6 ");
        check("nothing left", !t.pending() && !t.anySubscriber());
    }
    randomRuns();
    printf(g_failures ? "test_areacb: %d FAILED\n" : "test_areacb: all ok\n", g_failures);
    return g_failures != 0;
}
