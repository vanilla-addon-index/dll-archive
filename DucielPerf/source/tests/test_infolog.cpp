// Test for the session info log rules (src/core/infolog_core.h): what may be
// written about the player.
#include <stdio.h>
#include <string.h>

#include "../src/core/infolog_core.h"

using namespace infolog;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

int main() {
    printf("test_infolog\n");

    // The account name is never written, whatever the setting.
    check("accountName never written", !cvarAllowed("accountName", true) && !cvarAllowed("accountName", false));
    check("account-like and password-like keys never written",
          !cvarAllowed("ACCOUNTLIST", true) && !cvarAllowed("password", true) && !cvarAllowed("savedAccountName", true));
    check("realm and last character only with info_names",
          cvarAllowed("realmName", true) && !cvarAllowed("realmName", false) && !cvarAllowed("realmList", false) &&
              !cvarAllowed("lastCharacterIndex", false));
    check("graphics CVars always written", cvarAllowed("gxApi", false) && cvarAllowed("farclip", false) &&
                                               cvarAllowed("shadowLOD", false));

    char k[32], v[32];
    check("SET line parsed",
          parseCvarLine("SET gxResolution \"1920x1080\"\n", k, sizeof k, v, sizeof v) && !strcmp(k, "gxResolution") &&
              !strcmp(v, "1920x1080"));
    check("CRLF and spaces", parseCvarLine("  SET farclip \"1000\"\r\n", k, sizeof k, v, sizeof v) &&
                                 !strcmp(k, "farclip") && !strcmp(v, "1000"));
    check("empty value", parseCvarLine("SET realmName \"\"", k, sizeof k, v, sizeof v) && !strcmp(v, ""));
    check("other lines ignored", !parseCvarLine("# comment", k, sizeof k, v, sizeof v) &&
                                     !parseCvarLine("", k, sizeof k, v, sizeof v));
    check("long value truncated", parseCvarLine("SET x \"0123456789012345678901234567890123456789\"", k, sizeof k, v,
                                                sizeof v) &&
                                      strlen(v) == sizeof v - 1);

    check("path inside the WoW folder: relative",
          !strcmp(shownPath("D:\\OctoWoW\\dll\\nampower.dll", "D:\\OctoWoW\\"), "dll\\nampower.dll"));
    check("path outside: file name only (no user name)",
          !strcmp(shownPath("C:\\Users\\Someone\\AppData\\x\\hook.dll", "D:\\OctoWoW\\"), "hook.dll"));
    check("WoW folder compared without case", !strcmp(shownPath("d:\\octowow\\d3d9.dll", "D:\\OctoWoW\\"), "d3d9.dll"));

    printf(g_failures ? "test_infolog: %d FAILED\n" : "test_infolog: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
