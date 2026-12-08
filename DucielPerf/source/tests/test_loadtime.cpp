// Test for the UI load time tally (src/modules/loadtime_core.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/loadtime_core.h"

using namespace loadtime;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static const Entry *get(const Tally &t, const char *name) {
    for (uint32_t i = 0; i < t.used; i++)
        if (!strcmp(t.e[i].name, name)) return &t.e[i];
    return nullptr;
}

int main() {
    printf("test_loadtime\n");
    char k[NAME_MAX];
    keyOfPath("@Interface\\AddOns\\pfUI\\api\\api.lua", k);
    check("key: addon folder", !strcmp(k, "pfUI"));
    keyOfPath("Interface/AddOns/BigWigs/x.lua", k);
    check("key: '/' separators", !strcmp(k, "BigWigs"));
    keyOfPath("Interface\\FrameXML\\UIParent.lua", k);
    check("key: FrameXML", !strcmp(k, "(FrameXML)"));
    keyOfPath("foo.lua", k);
    check("key: other", !strcmp(k, "(other files)"));
    check("SavedVariables paths", isSavedVariables("WTF\\Account\\A\\SavedVariables\\pfUI.lua") &&
                                      isSavedVariables("WTF\\Account\\A\\R\\C\\savedvariables\\x.lua") &&
                                      !isSavedVariables("Interface\\AddOns\\x\\x.lua"));

    Tally t{(Entry *)calloc(SLOTS, sizeof(Entry))};
    t.clear();
    // FrameXML file outside any addon.
    t.file("@Interface\\FrameXML\\UIParent.lua", 50, 20);
    // pfUI depends on pfQuest: pfUI 0..1000, pfQuest 100..400 inside it.
    t.addonBegin("pfUI", 0);
    t.file("Interface\\AddOns\\pfUI\\api\\api.lua", 80, 30);
    t.addonBegin("pfQuest", 100);
    t.file("Interface\\AddOns\\pfQuest\\db\\units.lua", 250, 200);
    t.addonEnd(400);
    t.file("WTF\\Account\\A\\SavedVariables\\pfUI.lua", 120, 40);
    t.addonEnd(1000);
    t.addonBegin("BigWigs", 1000);
    t.addonEnd(1100);
    const Entry *pf = get(t, "pfUI"), *pq = get(t, "pfQuest"), *fx = get(t, "(FrameXML)");
    check("self time without the dependency", pf && pf->self == 700 && pq && pq->self == 300);
    check("files, compile, SavedVariables per addon",
          pf->files == 2 && pf->lua == 200 && pf->compile == 70 && pf->sv == 120 && pq->files == 1 && pq->compile == 200);
    check("outermost addon time and outside files", t.addons == 1000 + 100 && t.outside == 50 && fx && fx->self == 50);
    check("all compiling", t.compile == 20 + 30 + 200 + 40);
    int top[3];
    int n = t.top(top, 3);
    check("top by self time", n == 3 && !strcmp(t.e[top[0]].name, "pfUI") && !strcmp(t.e[top[1]].name, "pfQuest") &&
                                  !strcmp(t.e[top[2]].name, "BigWigs"));
    check("slow files, most first", t.nslow == 4 && t.slow[0].ticks == 250 &&
                                        !strcmp(t.slow[0].path, "Interface\\AddOns\\pfQuest\\db\\units.lua") &&
                                        t.slow[3].ticks == 50 && !strcmp(t.slow[3].path, "Interface\\FrameXML\\UIParent.lua"));
    t.addonBegin("Ace", 2000);
    t.script(300);
    t.toc(120);
    t.exists(7);
    t.addonEnd(2500);
    t.toc(99); // outside a load: ignored
    t.script(40);
    const Entry *ace = get(t, "Ace"), *after = get(t, "(events after loading)");
    check("scripts: to the addon being loaded, or after loading", ace && ace->scripts == 300 && ace->self == 500 &&
                                                                    after && after->scripts == 40 && after->self == 40 && t.scripts == 340 &&
                                                                    ace->toc == 120 && ace->exists == 7);
    t.ownScript("pfUI", 25);
    t.ownScript(nullptr, 5);
    check("own scripts by owner, Blizzard UI for none", get(t, "pfUI")->own == 25 && get(t, "(Blizzard UI scripts)")->own == 5);
    check("phases: first addon start, last addon end", t.anyAddon && t.firstAddon == 0 && t.lastAddonEnd == 2500);
    check("load counted once per call", pf->loads == 1 && get(t, "BigWigs")->loads == 1);

    for (int i = 0; i < 40; i++) t.file("x.lua", i, 0);
    check("slow file list keeps the slowest", t.nslow == TOP_FILES && t.slow[0].ticks == 250 && t.slow[TOP_FILES - 1].ticks >= 29);
    char longp[300];
    memset(longp, 'a', 299);
    longp[299] = 0;
    t.file(longp, 1000, 0);
    check("long paths keep their end", strlen(t.slow[0].path) == PATH_MAX_ - 1);

    // Deeper than DEPTH: counted without crashing, stack recovers.
    t.clear();
    for (int i = 0; i < DEPTH + 4; i++) t.addonBegin("deep", i);
    for (int i = DEPTH + 3; i >= 0; i--) t.addonEnd(100 + i);
    check("nesting deeper than the stack", t.depth == 0 && get(t, "deep")->loads == DEPTH);
    t.addonEnd(5); // unmatched end
    check("unmatched end ignored", t.depth == 0);

    t.clear();
    char name[16];
    for (int i = 0; i < SLOTS + 5; i++) {
        snprintf(name, sizeof name, "a%d", i);
        t.addonBegin(name, 0);
        t.addonEnd(1);
    }
    check("full table: the rest dropped", t.used == SLOTS && t.dropped == 5 && t.addons == SLOTS + 5);
    static Handlers hs;
    hs.clear();
    hs.add("@Interface\\AddOns\\pfUI\\api\\api.lua", 1044, 30);
    hs.add("@Interface\\AddOns\\pfUI\\api\\api.lua", 1044, 20);
    hs.add("@Interface\\FrameXML\\UIParent.lua", 7, 60);
    int ht[2];
    int hn = hs.top(ht, 2);
    check("handlers: per function, AddOns prefix dropped, most first",
          hn == 2 && !strcmp(hs.h[ht[0]].key, "Interface\\FrameXML\\UIParent.lua:7") &&
              !strcmp(hs.h[ht[1]].key, "pfUI\\api\\api.lua:1044") && hs.h[ht[1]].calls == 2 && hs.h[ht[1]].ticks == 50);
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
