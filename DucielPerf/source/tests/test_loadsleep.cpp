// Test for the loader Sleep patch (src/modules/loadsleep_core.h) on a fake
// copy of the client's code at 0x4434D2.
#include <stdio.h>
#include <string.h>

#include "../src/modules/loadsleep_core.h"

static int g_failures, g_writes;

static void check(const char *what, bool ok) {
    printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static void write(uint8_t *p, uint8_t v) {
    g_writes++;
    *p = v;
}

int main() {
    printf("test_loadsleep\n");
    uint8_t buf[16];
    memset(buf, 0xCC, sizeof buf);
    memcpy(buf, loadsleep::k_code, loadsleep::LEN);
    check("client's code recognised", loadsleep::check(buf) == loadsleep::ORIGINAL);

    check("switch on: accepted", loadsleep::set(buf, true, write));
    check("switch on: Sleep(0), one byte written", buf[1] == 0 && g_writes == 1);
    check("switch on: only byte 1 changed",
          memcmp(buf, loadsleep::k_code, 1) == 0 && memcmp(buf + 2, loadsleep::k_code + 2, loadsleep::LEN - 2) == 0 &&
              buf[loadsleep::LEN] == 0xCC);
    check("patched code recognised", loadsleep::check(buf) == loadsleep::PATCHED);
    check("switch on again: no write", loadsleep::set(buf, true, write) && g_writes == 1);

    check("switch off: accepted", loadsleep::set(buf, false, write));
    check("switch off: client's bytes restored", memcmp(buf, loadsleep::k_code, loadsleep::LEN) == 0 && g_writes == 2);

    // Another DLL changed the call (e.g. a detour) or the duration.
    uint8_t other[16];
    memcpy(other, loadsleep::k_code, loadsleep::LEN);
    other[6] = 0x11;
    check("different call target: unknown", loadsleep::check(other) == loadsleep::UNKNOWN);
    check("different call target: not written", !loadsleep::set(other, true, write) && g_writes == 2 && other[1] == 1);
    memcpy(other, loadsleep::k_code, loadsleep::LEN);
    other[1] = 5;
    check("Sleep(5): unknown, not written", !loadsleep::set(other, true, write) && other[1] == 5 && g_writes == 2);
    memset(other, 0x90, sizeof other);
    check("NOPed out: unknown", loadsleep::check(other) == loadsleep::UNKNOWN);

    // loadwait: the main thread's loading-screen wait loop (0x443DE1), same
    // patch, its own bytes (different call displacement).
    printf("loadwait (0x443DE1):\n");
    uint8_t wait[16];
    memset(wait, 0xCC, sizeof wait);
    memcpy(wait, loadsleep::k_wait_code, loadsleep::LEN);
    int w0 = g_writes;
    check("wait loop: client's code recognised", loadsleep::check(wait, loadsleep::k_wait_code) == loadsleep::ORIGINAL);
    check("wait loop: not mistaken for the loader's code", loadsleep::check(wait) == loadsleep::UNKNOWN);
    check("wait loop: loader's code not accepted as the wait loop",
          loadsleep::check(loadsleep::k_code, loadsleep::k_wait_code) == loadsleep::UNKNOWN);
    check("wait loop: displacement targets 0x429D50",
          loadsleep::WAIT_ADDR + 10 + *(const int32_t *)(loadsleep::k_wait_code + 6) == 0x429D50 &&
              loadsleep::ADDR + 10 + *(const int32_t *)(loadsleep::k_code + 6) == 0x429D50);
    check("wait loop on: accepted", loadsleep::set(wait, true, write, loadsleep::k_wait_code));
    check("wait loop on: Sleep(0), one byte written", wait[1] == 0 && g_writes == w0 + 1);
    check("wait loop on: only byte 1 changed",
          wait[0] == 0xB9 && memcmp(wait + 2, loadsleep::k_wait_code + 2, loadsleep::LEN - 2) == 0 &&
              wait[loadsleep::LEN] == 0xCC);
    check("wait loop: patched code recognised", loadsleep::check(wait, loadsleep::k_wait_code) == loadsleep::PATCHED);
    check("wait loop off: client's bytes restored",
          loadsleep::set(wait, false, write, loadsleep::k_wait_code) &&
              memcmp(wait, loadsleep::k_wait_code, loadsleep::LEN) == 0 && g_writes == w0 + 2);
    memcpy(other, loadsleep::k_wait_code, loadsleep::LEN);
    other[5] = 0xE9; // detoured into a jump
    check("wait loop, call turned into a jmp: not written",
          !loadsleep::set(other, true, write, loadsleep::k_wait_code) && other[1] == 1 && g_writes == w0 + 2);

    printf("test_loadsleep: %s\n", g_failures ? "FAILED" : "all passed");
    return g_failures ? 1 : 0;
}
