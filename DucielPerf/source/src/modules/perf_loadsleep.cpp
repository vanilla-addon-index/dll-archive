// Loading screens: two Sleep(1) -> Sleep(0) one-byte patches (the immediate
// of `mov ecx,1` before `call 0x429D50`), each only when the code is the
// client's. See docs/loading-screen-analysis.md and loadsleep_core.h.
//   loadsleep: the async loader thread sleeps 1 ms after every file it loads
//              (0x4434D2), ~2 ms per texture on a loading screen.
//   loadwait:  the main thread's loading-screen wait loop (0x443D30) polls
//              the loader with Sleep(1) (0x443DE1).
// 0.9.25: one setting, `loadsleep` ("Faster loading screens"), drives both
// patches (the old `loadwait` key is no longer read). Each site still checks
// its own bytes: if another DLL changed one, the other is still applied.
#include <stdio.h>

#include "../core/core.h"
#include "loadsleep_core.h"
#include "perf.h"

namespace perf {

Switch g_sw_loadsleep, g_sw_loadwait;

namespace {

struct Site {
    const char *key, *what;
    uintptr_t addr;
    const uint8_t *k;
    Switch *sw;
    uint8_t *code() const { return (uint8_t *)addr; }
};

const Site k_loader = {"loadsleep", "loader Sleep(1) after each file", loadsleep::ADDR, loadsleep::k_code,
                       &g_sw_loadsleep};
const Site k_wait = {"loadsleep", "loading-screen wait loop Sleep(1)", loadsleep::WAIT_ADDR, loadsleep::k_wait_code,
                     &g_sw_loadwait};

void writeByte(uint8_t *p, uint8_t v) { patch_bytes((uintptr_t)p, &v, 1); }

// Checked at startup even when the key is 0, so it can be switched on live.
bool install(const Site &s) {
    if (loadsleep::check(s.code(), s.k) == loadsleep::UNKNOWN) {
        char hex[3 * loadsleep::LEN + 1];
        for (size_t i = 0; i < loadsleep::LEN; i++) snprintf(hex + 3 * i, 4, "%02X ", s.code()[i]);
        hex[3 * loadsleep::LEN - 1] = 0;
        LOG("perf: %s at 0x%X is not the client's code (%s; patched by another DLL?); left unchanged", s.what,
            (unsigned)s.addr, hex);
        return false;
    }
    bool on = config_int(s.key, 1) != 0;
    loadsleep::set(s.code(), on, writeByte, s.k);
    s.sw->installed = true;
    s.sw->on = on;
    if (on) LOG("perf: %s -> Sleep(0) (applied)", s.what);
    else LOG("perf: %s unchanged (%s=0)", s.what, s.key);
    return on;
}

bool set(const Site &s, bool on) {
    if (!s.sw->installed) return !on;
    if (!loadsleep::set(s.code(), on, writeByte, s.k)) return false;
    s.sw->on = on;
    LOG("perf: %s %s", s.what, on ? "-> Sleep(0)" : "restored");
    return true;
}

} // namespace

bool installLoadSleep() { return install(k_loader); }
bool installLoadWait() { return install(k_wait); }
// Both patches; true when every installed site took the change.
bool setLoadSleep(bool on) {
    bool a = set(k_loader, on), b = set(k_wait, on);
    return a && b;
}
bool loadSleepOn() { return g_sw_loadsleep.active() || g_sw_loadwait.active(); }
bool loadSleepInstalled() { return g_sw_loadsleep.installed || g_sw_loadwait.installed; }

} // namespace perf
