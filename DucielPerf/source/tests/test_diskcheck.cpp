// Test for the per-folder tally of the disk check (src/modules/diskcheck_core.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/diskcheck_core.h"

using namespace diskcheck;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static bool key(const char *path, const char *base, const char *want) {
    char k[KEY_MAX];
    folderKey(path, base, k);
    if (strcmp(k, want) != 0) printf("    %s -> %s (want %s)\n", path, k, want);
    return strcmp(k, want) == 0;
}

int main() {
    printf("test_diskcheck\n");
    const char *base = "d:\\octowow\\";
    check("game folder removed, three folders kept",
          key("D:\\OctoWoW\\Interface\\AddOns\\pfUI\\modules\\x.lua", base, "interface\\addons\\pfui"));
    check("relative path, '/' read as '\\'", key("Interface/AddOns/pfUI/x.toc", base, "interface\\addons\\pfui"));
    check("file in the game folder -> .", key("D:\\OctoWoW\\WoW.exe", base, "."));
    check("bare name -> .", key("patch.MPQ", base, "."));
    check("shallow folder", key("D:\\OctoWoW\\WTF\\Config.wtf", base, "wtf"));
    check("other drive kept whole", key("C:\\Temp\\a\\b\\c\\d.txt", base, "c:\\temp\\a"));
    check("doubled separators", key("Data\\\\enUS\\x.mpq", base, "data\\enus"));
    check("no base", key("Logs\\a.log", "", "logs"));
    char longp[400];
    strcpy(longp, "Interface\\");
    for (int i = 0; i < 200; i++) strcat(longp, "a");
    strcat(longp, "\\x.lua");
    char k[KEY_MAX];
    folderKey(longp, base, k);
    check("long folder cut to KEY_MAX", strlen(k) == KEY_MAX - 1);

    Tally t{(Entry *)calloc(SLOTS, sizeof(Entry)), 0, 0, 0, 0, 0};
    for (int i = 0; i < 50; i++) t.add("interface\\addons\\pfui", true, 2);
    for (int i = 0; i < 30; i++) t.add("wtf\\account\\x", i % 2, 1);
    for (int i = 0; i < 70; i++) t.add("logs", false, 3);
    t.add(".", true, 1);
    const Entry *top[3];
    int n = t.top(top, 3);
    check("totals", t.calls == 151 && t.found == 66 && t.ticks == 100 + 30 + 210 + 1 && t.used == 4);
    check("top 3 in order of calls", n == 3 && !strcmp(top[0]->key, "logs") &&
                                         !strcmp(top[1]->key, "interface\\addons\\pfui") &&
                                         !strcmp(top[2]->key, "wtf\\account\\x"));
    check("per-folder found and time", top[1]->found == 50 && top[1]->ticks == 100 && top[2]->found == 15);
    const Entry *top10[10];
    check("fewer folders than asked", t.top(top10, 10) == 4);

    char name[32];
    for (int i = 0; i < 2000; i++) {
        snprintf(name, sizeof name, "f%d", i);
        t.add(name, false, 0);
    }
    check("table full: the rest counted as other", t.used == SLOTS / 4 * 3 && t.other == 2000 - (SLOTS / 4 * 3 - 4));
    t.add("logs", false, 0);
    check("known folders still counted when full", top[0]->calls == 71);
    t.clear();
    check("clear", t.calls == 0 && t.used == 0 && t.other == 0 && t.top(top, 3) == 0);
    t.add("logs", true, 5);
    check("works after clear", t.used == 1 && t.top(top, 3) == 1 && top[0]->calls == 1);

    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
