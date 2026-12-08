// Test for the folder walk skip rules (src/modules/walkskip_core.h).
#include <stdio.h>

#include "../src/modules/walkskip_core.h"

using walkskip::skipFolder;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

int main() {
    printf("test_walkskip\n");
    check("root (empty rel) walked", !skipFolder("", true) && !skipFolder(nullptr, true));
    check("game folders walked",
          !skipFolder("Interface", true) && !skipFolder("Data", true) && !skipFolder("WTF", true) &&
              !skipFolder("CustomData", true) && !skipFolder("WDB", true) && !skipFolder("dll", true));
    check("addon folders walked", !skipFolder("Interface\\AddOns", true) && !skipFolder("Interface\\AddOns\\pfUI", true) &&
                                      !skipFolder("Interface\\AddOns\\pfUI\\libs", true));
    check("'.' folders skipped at any depth",
          skipFolder(".tmp.driveupload", true) && skipFolder("Interface\\AddOns\\.claude", true) &&
              skipFolder("Interface\\AddOns\\BigWigs\\.git", true) && skipFolder("x/y/.git", false));
    check("'.' and '..' never skipped", !skipFolder(".", true) && !skipFolder("a\\..", true));
    check("'_' folders skipped in the game folder only",
          skipFolder("_claude_sync", true) && skipFolder("_backup", true) && !skipFolder("_backup", false) &&
              !skipFolder("Interface\\AddOns\\pfUI\\_libs", true));
    check("named folders, any case, top level only",
          skipFolder("Screenshots", true) && skipFolder("logs", true) && skipFolder("ERRORS", true) &&
              skipFolder("Documentation", true) && !skipFolder("Interface\\Logs", true) && !skipFolder("Logs", false));
    check("near names walked", !skipFolder("LogsOld", true) && !skipFolder("Log", true) && !skipFolder("Screenshot", true));
    check("trailing separator", skipFolder("Logs\\", true) && skipFolder("a\\.git\\", true) && !skipFolder("a\\Logs\\", true));
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
