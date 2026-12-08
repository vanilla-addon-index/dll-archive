// Test for the world model pool accounting (src/modules/modelpool_core.h).
#include <stdio.h>
#include <string.h>

#include "../src/modules/modelpool_core.h"

using namespace modelpool;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

int main() {
    printf("test_modelpool\n");
    char name[NAME];
    check("addon of chunk", addonOfChunk("@Interface\\AddOns\\BigWigs\\Areas.lua", name, NAME) && !strcmp(name, "BigWigs"));
    check("any case, '/' separators", addonOfChunk("@interface/addons/DucielAggro/x/y.lua", name, NAME) &&
                                          !strcmp(name, "DucielAggro"));
    check("not an addon file", !addonOfChunk("@Interface\\FrameXML\\UIParent.lua", name, NAME) &&
                                   !addonOfChunk("=SlashCmd", name, NAME) && !addonOfChunk("local x", name, NAME) &&
                                   !addonOfChunk("@Interface\\AddOns\\x.lua", name, NAME) && !addonOfChunk(nullptr, name, NAME));
    check("reason strings", !strcmp(reasonText(R_POOL_FULL), "pool full") && !strcmp(reasonText(R_ADDON_CAP), "addon cap") &&
                                !strcmp(reasonText(R_GROUND_FULL), "ground shapes full") && !strcmp(reasonText(99), "?"));

    static Pool p;
    p.capacity = 10;
    p.capPct = 50;
    int bw = p.addonIndex("BigWigs"), da = p.addonIndex("DucielAggro");
    check("addon index, same name same index, none for empty", bw == 0 && da == 1 && p.addonIndex("BigWigs") == 0 &&
                                                                  p.addonIndex(nullptr) == -1 && p.addonIndex("") == -1);
    check("cap: half the pool", p.addonCap() == 5);
    int admitted = 0;
    for (int i = 0; i < 5; i++)
        if (p.admit(da) == -1) p.added(da), admitted++;
    check("below the cap: admitted", admitted == 5);
    check("runaway addon stopped at its cap", p.admit(da) == R_ADDON_CAP && p.a[da].models == 5);
    p.refuse(R_ADDON_CAP, da);
    check("others still spawn", p.admit(bw) == -1);
    for (int i = 0; i < 3; i++) p.added(bw);
    p.added(-1), p.added(-1); // unattributed: pool only
    check("pool full for everyone", p.admit(bw) == R_POOL_FULL && p.admit(-1) == R_POOL_FULL && p.alive == 10);
    p.refuse(R_POOL_FULL, bw);
    p.refuse(R_POOL_FULL, -1);
    check("refusals by reason and addon", p.refusals[R_ADDON_CAP] == 1 && p.refusals[R_POOL_FULL] == 2 &&
                                             p.a[da].refused == 1 && p.a[bw].refused == 1);
    p.removed(da);
    p.removed(-1);
    check("removal frees pool and addon count, peak kept", p.alive == 8 && p.peak == 10 && p.a[da].models == 4 &&
                                                               p.admit(da) == -1);
    p.capPct = 0;
    check("cap 0: none", p.addonCap() == 10);
    p.capPct = 100;
    check("cap 100: none", p.addonCap() == 10);
    p.capPct = 1;
    check("tiny cap: at least one", p.addonCap() == 1);
    for (int i = 0; i < 40; i++) p.removed(da);
    check("removals never go negative", p.a[da].models == 0 && p.alive >= 0);
    for (int i = 0; i < 2 * ADDONS; i++) {
        snprintf(name, sizeof name, "a%d", i);
        p.addonIndex(name);
    }
    check("addon table full: the rest share the pool", p.n == ADDONS && p.addonIndex("zzz") == -1);
    check("respawn delays: 0, 0, 1, 2, 4, 8, 16 s", respawnDelay(0) == 0 && respawnDelay(1) == 0 && respawnDelay(2) == 1000 &&
                                                       respawnDelay(3) == 2000 && respawnDelay(6) == 16000);
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
