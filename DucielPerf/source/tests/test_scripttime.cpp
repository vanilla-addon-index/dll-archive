// Test for script handler time in play (src/modules/scripttime_core.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/scripttime_core.h"

using namespace scripttime;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static int run(State &s, int entry, int64_t t0, int64_t t1) {
    s.enter(entry, t0);
    s.leave(t1);
    return entry;
}

int main() {
    printf("test_scripttime\n");
    char k[KEY];
    int m = chunkName("@Interface\\AddOns\\pfUI\\modules\\chat.lua", k, KEY - 12);
    k[m] = 0;
    check("chunk name: AddOns prefix dropped", !strcmp(k, "pfUI\\modules\\chat.lua"));
    m = chunkName("@interface/addons/X/y.lua", k, KEY - 12);
    k[m] = 0;
    check("chunk name: any case, '/' separators", !strcmp(k, "X/y.lua"));
    m = chunkName("@Interface\\FrameXML\\UIParent.lua", k, KEY - 12);
    k[m] = 0;
    check("chunk name: other paths kept", !strcmp(k, "Interface\\FrameXML\\UIParent.lua"));
    m = chunkName("=PlayerFrame:OnLoad", k, KEY - 12);
    k[m] = 0;
    check("chunk name: '=' names", !strcmp(k, "PlayerFrame:OnLoad"));
    m = chunkName("local a = 1\nreturn a", k, KEY - 12);
    k[m] = 0;
    check("chunk name: code text, first line", !strcmp(k, "[string \"local a = 1...\"]"));
    m = chunkName("x\ty", k, KEY - 12);
    k[m] = 0;
    check("chunk name: control chars, no dots when complete", !strcmp(k, "[string \"x y\"]"));
    char longp[300] = "@";
    memset(longp + 1, 'a', 290);
    longp[291] = 0;
    m = chunkName(longp, k, KEY - 12);
    check("chunk name: long paths keep their end, fit", m == KEY - 13);

    State *ps = (State *)calloc(1, sizeof(State));
    State &s = *ps;
    s.clear();
    int dummyA, dummyB, srcA, srcB;
    const char *file = "@Interface\\AddOns\\pfUI\\pfUI.lua";
    int a = s.resolve(&dummyA, &srcA, file, 363, "pfUI");
    int a2 = s.resolve(&dummyA, &srcA, file, 363, "pfUI");
    int b = s.resolve(&dummyB, &srcB, "@Interface\\AddOns\\Ace\\x.lua", 10, nullptr);
    check("resolve: same Proto, same entry; key file:line", a == 0 && a2 == 0 && b == 1 && !strcmp(s.e[a].key, "pfUI\\pfUI.lua:363"));
    // Another Proto (a closure made again) with the same file:line: same entry.
    int c = s.resolve(&dummyB, &srcA, file, 363, "pfUI");
    check("same file:line from another Proto: same entry", c == a && s.used == 2);
    // A collected Proto's address reused by another function: new key.
    int d = s.resolve(&dummyA, &srcB, "@Interface\\AddOns\\Ace\\x.lua", 99, nullptr);
    check("reused address, other function: own entry", d == 2 && !strcmp(s.e[d].key, "Ace\\x.lua:99"));
    check("owner: the file's addon folder over the owner word", s.e[a].owner >= 0 && !strcmp(s.o[s.e[a].owner].name, "pfUI") &&
                                                     !strcmp(s.o[s.e[b].owner].name, "Ace"));
    int pq = s.resolve(&srcB, &dummyA, "@Interface\\AddOns\\pfQuest\\map.lua", 1461, "pfUI");
    int xml = s.resolve(&srcA, &dummyB, "PallyPowerBuffBar:OnUpdate", 0, nullptr);
    int fx = s.resolve(&dummyA, &dummyA, "@Interface\\FrameXML\\UIParent.lua", 5, nullptr);
    check("owner word kept outside AddOns, Blizzard UI for none",
          !strcmp(s.o[s.e[pq].owner].name, "pfQuest") && !strcmp(s.o[s.e[xml].owner].name, "(Blizzard UI)") &&
              !strcmp(s.o[s.e[fx].owner].name, "(Blizzard UI)"));

    // Nesting: a 0..100 runs b 20..50 inside it.
    s.enter(a, 0);
    run(s, b, 20, 50);
    s.leave(100);
    run(s, a, 200, 210);
    check("exclusive time, runs, slowest run", s.e[a].self == 80 && s.e[a].calls == 2 && s.e[a].max == 70 &&
                                                    s.e[b].self == 30 && s.e[b].calls == 1);
    check("totals: all time once", s.total == 110 && s.calls == 3);
    check("owner totals", s.o[s.e[a].owner].self == 80 && s.o[s.e[a].owner].calls == 2);
    int64_t wt;
    int w = s.takeWorst(&wt);
    check("worst run since last take", w == a && wt == 70);
    w = s.takeWorst(&wt);
    check("worst starts over", w == -1 && wt == 0);
    int top[2];
    int n = s.top(top, 2);
    check("top by exclusive time", n == 2 && top[0] == a && top[1] == b);

    // Deeper than the stack, and unmatched leaves.
    for (int i = 0; i < DEPTH + 5; i++) s.enter(b, 1000 + i);
    for (int i = 0; i < DEPTH + 5; i++) s.leave(2000 + i);
    s.leave(3000);
    check("nesting deeper than the stack, unmatched leave", s.depth == 0);

    // Table full: runs counted as dropped, still paired.
    s.reset();
    check("reset: counts zero, entries kept", s.used == 6 && s.e[a].calls == 0 && s.total == 0 && s.calls == 0);
    run(s, -1, 0, 5);
    check("untallied run: dropped, time kept", s.dropped == 1 && s.total == 5 && s.calls == 0);
    int other = s.other("Foo");
    check("non-Lua scripts", other >= 0 && !strcmp(s.e[other].key, "(not a Lua function)"));

    // 0.9.65: per-frame tallies (benchmark spikes).
    s.clear();
    static int fp[3];
    int fa = s.resolve(&fp[0], &fp[0], "@Interface\\AddOns\\pfUI\\a.lua", 1, "pfUI");
    int fb = s.resolve(&fp[1], &fp[1], "@Interface\\AddOns\\BigWigs\\b.lua", 2, "BigWigs");
    run(s, fa, 0, 10);
    check("frameOn off: nothing tallied per frame", s.nftouched == 0 && s.ftotal == 0);
    s.frameOn = true;
    run(s, fa, 0, 10);
    run(s, fb, 0, 30);
    run(s, fa, 0, 5);
    s.enter(fa, 100); // fa runs 50, of it fb 20 inside: fa 30 exclusive
    run(s, fb, 110, 130);
    s.leave(150);
    check("frame: exclusive time per function", s.fself[fa] == 45 && s.fcalls[fa] == 3 && s.fself[fb] == 50 &&
                                                    s.fcalls[fb] == 2 && s.ftotal == 95);
    int ft[2];
    int fn = s.frameTop(ft, 2);
    check("frame top: slowest first", fn == 2 && ft[0] == fb && ft[1] == fa);
    int64_t own[OWNERS] = {0};
    s.frameOwners(own);
    check("frame owners", own[s.e[fa].owner] == 45 && own[s.e[fb].owner] == 50);
    s.frameClear();
    check("frame clear", s.nftouched == 0 && s.ftotal == 0 && s.fself[fa] == 0 && s.fcalls[fb] == 0 &&
                             s.e[fa].self == 55 && s.e[fa].calls == 4);
    fn = s.frameTop(ft, 2);
    check("empty frame: no top", fn == 0);
    s.frameOn = false;

    s.clear();
    static int protos[CAP + 10];
    char path[64];
    int got = 0;
    for (int i = 0; i < CAP + 10; i++) {
        snprintf(path, sizeof path, "@f%d.lua", i);
        if (s.resolve(&protos[i], &protos[i], path, 1, "x") >= 0) got++;
    }
    check("full table: the rest not tallied", got == CAP && s.used == CAP);
    // Everything still found after the cache filled up.
    int again = 0;
    for (int i = 0; i < CAP; i++) {
        snprintf(path, sizeof path, "@f%d.lua", i);
        if (s.resolve(&protos[i], &protos[i], path, 1, "x") == i) again++;
    }
    check("every entry found again", again == CAP);
    free(ps);
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
