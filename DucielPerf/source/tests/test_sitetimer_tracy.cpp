// test_sitetimer_tracy: every test_sitetimer case again, with the Tracy build's
// zones (DP_TRACY, tracy=1) and the Tracy client running, so each timed call also
// goes through dptracy::zoneBegin/zoneEnd inside the thunks (x87 results,
// recursion past the shadow stack, the other thread, switching a site back).
// Built without TRACY_ON_DEMAND (run_tests.sh) so the zones are really queued
// with no profiler connected.
#include <stdio.h>
#include <tracy/TracyC.h>

#include "../src/core/dptracy.h"

int config_int(const char *key, int def) { return key && !__builtin_strcmp(key, "tracy") ? 1 : def; }
void log_write(const char *, ...) {}

#define main sitetimer_main
#include "test_sitetimer.cpp"
#undef main

int main() {
    printf("test_sitetimer_tracy\n");
    dptracy::init();
    if (!dptracy::on()) { printf("  tracy=1 not seen\n"); return 1; }
    dptracy::frameMark(); // starts the client, as the first SceneEnd does in game
    if (!___tracy_profiler_started()) { printf("  Tracy client not started\n"); return 1; }
    int r = sitetimer_main();

    // Counter zones (fstats::begin(Counter) / end): only the newest one closes.
    int bad = 0;
    auto expect = [&](const char *what, bool ok) {
        printf("  %-62s %s\n", what, ok ? "ok" : "FAILED");
        bad += !ok;
    };
    sitetimer::setName(0, "wrScene");
    dptracy::counterBegin(1, "worldRender", 100);
    dptracy::counterBegin(2, "packet", 200);
    expect("counter zones: two open", dptracy::counterDepth() == 2);
    dptracy::counterEnd(1, 100);
    expect("end of the outer zone while the inner is open: ignored", dptracy::counterDepth() == 2);
    dptracy::counterEnd(2, 999);
    expect("end with another start time: ignored", dptracy::counterDepth() == 2);
    dptracy::counterEnd(2, 200);
    dptracy::counterEnd(1, 100);
    expect("inner then outer: both closed", dptracy::counterDepth() == 0);
    dptracy::counterEnd(1, 100);
    expect("end with no zone open: nothing", dptracy::counterDepth() == 0);
    for (int i = 0; i < 100; i++) dptracy::counterBegin(3, "deep", i);
    expect("past 64 open zones: the rest not opened", dptracy::counterDepth() == 64);
    for (int i = 99; i >= 0; i--) dptracy::counterEnd(3, i);
    expect("closing them all in order: depth 0", dptracy::counterDepth() == 0);
    dptracy::frameMark();
    if (bad) printf("FAILED (%d counter zone failure%s)\n", bad, bad == 1 ? "" : "s");
    return r || bad;
}
