// Test for the unit argument of the DP_ functions and the centre of
// DP_GetNearbyCreatures(range [, unit]) (src/modules/unitarg_core.h).
#include <stdio.h>
#include <string.h>

#include "../src/modules/unitarg_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

struct V { float x, y, z; };
static const uint64_t PET = 0xF140000123000456ull, MOB = 0xF130000ABC001234ull;

// The game's side: "pet" and "player" are tokens it knows; PET and MOB have positions.
static uint64_t tokenGuid(const char *t) {
    if (strcmp(t, "pet") == 0) return PET;
    if (strcmp(t, "player") == 0) return 0x10;
    return 0;
}
static bool position(uint64_t g, V *out) {
    if (g == PET) { *out = {100, 200, 5}; return true; }
    if (g == MOB) { *out = {-50, 7, 1}; return true; }
    return false;
}
static uint64_t res(const char *s) { return unitarg::resolve(s, tokenGuid); }
static bool same(V a, V b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

int main() {
    printf("test_unitarg\n");
    uint64_t g = 0;
    check("GUID string parsed", unitarg::parseGuid("0xF130000ABC001234", &g) && g == MOB);
    check("GUID string, upper X", unitarg::parseGuid("0XF130000ABC001234", &g) && g == MOB);
    check("token is not a GUID string", !unitarg::parseGuid("pet", &g));
    check("token resolved", res("pet") == PET);
    check("GUID string resolved as is", res("0xF130000ABC001234") == MOB);
    check("unknown token: 0", res("focus") == 0);
    check("empty / null: 0", res("") == 0 && res(nullptr) == 0);
    check("bad GUID string: 0", res("0xzz") == 0);

    const V me = {1, 2, 3};
    V c;
    check("no unit: player, true", unitarg::centre(false, 0, position, me, &c) && same(c, me));
    check("token found: its position, true", unitarg::centre(true, res("pet"), position, me, &c) && same(c, V{100, 200, 5}));
    check("GUID found: its position, true",
          unitarg::centre(true, res("0xF130000ABC001234"), position, me, &c) && same(c, V{-50, 7, 1}));
    c = {9, 9, 9};
    check("unknown token: player, false", !unitarg::centre(true, res("focus"), position, me, &c) && same(c, me));
    c = {9, 9, 9};
    check("GUID not known (despawned): player, false",
          !unitarg::centre(true, res("0xF130000ABC009999"), position, me, &c) && same(c, me));
    c = {9, 9, 9};
    check("token without position: player, false", !unitarg::centre(true, res("player"), position, me, &c) && same(c, me));

    printf(g_failures ? "test_unitarg: %d FAILED\n" : "test_unitarg: ok\n", g_failures);
    return g_failures ? 1 : 0;
}
