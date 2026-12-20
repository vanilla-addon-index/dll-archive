// Test for prologue checks before a detour (src/modules/prologue_core.h, 1.2):
// the bytes of a 14 Dec 2026 dump (0x648A30 detoured by ClassicAPI, 0x4BBEC0
// by a nampower stub; nampower 5 and UnitXP v94 detour 0x648A30 too), then a
// real chain: a function in executable memory detoured by "another DLL" (jmp
// rel32 + int3 padding, its own trampoline), then by our MinHook on top: both
// run, the function once.
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "MinHook.h"
#include "../src/modules/prologue_core.h"

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

// perf_loadtime's k_exists and worldmarkers' k_set_raid_target.
static const uint8_t k_exists[] = {0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x04, 0x01, 0x00, 0x00, 0x8B, 0x4D, 0x0C};
static const uint8_t k_srt[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x24, 0x53, 0x56, 0x57};
static const uintptr_t WOW_LO = 0x400000, WOW_HI = 0xD00000;

static volatile LONG g_other, g_ours;
typedef int(__cdecl *Fn)(int);
static Fn g_orig;
static int __cdecl ourDetour(int x) {
    g_ours++;
    return g_orig(x) + 1;
}

int main() {
    printf("test_prologue\n");
    using namespace prologue;

    // --- Bytes from the dump (ClassicAPI 1.25.0, nampower 4.x) ---
    const uint8_t dump_exists[] = {0xE9, 0x4F, 0x9A, 0x69, 0x68, 0x04, 0x01, 0x00, 0x00, 0x8B, 0x4D, 0x0C};
    const uint8_t dump_srt[] = {0xE9, 0x3B, 0x41, 0x62, 0x18, 0xCC, 0x53, 0x56, 0x57};
    check("client bytes: CLIENT", prologue::check(k_exists, 0x648A30, k_exists, sizeof k_exists, WOW_LO, WOW_HI) == CLIENT);
    check("0x648A30 jmp to ClassicAPI.dll (0x68CE2484): OTHER_DLL",
          prologue::check(dump_exists, 0x648A30, k_exists, sizeof k_exists, WOW_LO, WOW_HI) == OTHER_DLL &&
              jmpTarget(dump_exists, 0x648A30) == 0x68CE2484);
    check("0x4BBEC0 jmp to a stub (0x18AE0000), int3 padding: OTHER_DLL",
          prologue::check(dump_srt, 0x4BBEC0, k_srt, sizeof k_srt, WOW_LO, WOW_HI) == OTHER_DLL &&
              jmpTarget(dump_srt, 0x4BBEC0) == 0x18AE0000);

    // --- Refused ---
    uint8_t b[sizeof k_srt];
    memcpy(b, dump_srt, sizeof b);
    b[7] = 0x90; // the client's bytes after the jump differ
    check("jmp out, then other bytes: CHANGED", prologue::check(b, 0x4BBEC0, k_srt, sizeof k_srt, WOW_LO, WOW_HI) == CHANGED);
    memcpy(b, dump_srt, sizeof b);
    int32_t rel = (int32_t)(0x500000 - (0x4BBEC0 + 5));
    memcpy(b + 1, &rel, 4);
    check("jmp inside WoW.exe: CHANGED", prologue::check(b, 0x4BBEC0, k_srt, sizeof k_srt, WOW_LO, WOW_HI) == CHANGED);
    memcpy(b, dump_srt, sizeof b);
    b[0] = 0xE8;
    check("call instead of jmp: CHANGED", prologue::check(b, 0x4BBEC0, k_srt, sizeof k_srt, WOW_LO, WOW_HI) == CHANGED);
    memcpy(b, k_srt, sizeof b);
    b[3] = 0x81;
    check("other client bytes: CHANGED", prologue::check(b, 0x4BBEC0, k_srt, sizeof k_srt, WOW_LO, WOW_HI) == CHANGED);
    memcpy(b, dump_srt, sizeof b);
    b[5] = 0x00;
    check("jmp out, padding not int3/nop: CHANGED", prologue::check(b, 0x4BBEC0, k_srt, sizeof k_srt, WOW_LO, WOW_HI) == CHANGED);

    // --- Real chain ---
    // The "client" function: k_srt; mov eax,[ebp+8]; add eax,eax; pop edi/esi/ebx; mov esp,ebp; pop ebp; ret.
    uint8_t *client = (uint8_t *)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    uint8_t *other = (uint8_t *)VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    check("code buffers", client && other);
    if (!client || !other) return 1;
    const uint8_t body[] = {0x8B, 0x45, 0x08, 0x01, 0xC0, 0x5F, 0x5E, 0x5B, 0x8B, 0xE5, 0x5D, 0xC3};
    memcpy(client, k_srt, sizeof k_srt);
    memcpy(client + sizeof k_srt, body, sizeof body);
    const Fn fn = (Fn)(void *)client;
    check("client function: 2x", fn(21) == 42);
    const uintptr_t lo = (uintptr_t)client, hi = lo + 4096; // the "client's image"
    check("real client bytes: CLIENT", prologue::check(client, lo, k_srt, sizeof k_srt, lo, hi) == CLIENT);

    // Another DLL: inc [g_other]; the 6 bytes it moved (push ebp; mov ebp,esp; sub esp,24); jmp client+6.
    uint8_t *p = other;
    *p++ = 0xFF, *p++ = 0x05;
    LONG *cnt = (LONG *)&g_other;
    memcpy(p, &cnt, 4), p += 4;
    memcpy(p, client, 6), p += 6;
    *p++ = 0xE9;
    rel = (int32_t)((uintptr_t)(client + 6) - ((uintptr_t)p + 4));
    memcpy(p, &rel, 4), p += 4;
    client[0] = 0xE9;
    rel = (int32_t)((uintptr_t)other - ((uintptr_t)client + 5));
    memcpy(client + 1, &rel, 4);
    client[5] = 0xCC;
    check("other DLL's detour: 2x, it ran", fn(21) == 42 && g_other == 1);
    check("other DLL's detour: OTHER_DLL", prologue::check(client, lo, k_srt, sizeof k_srt, lo, hi) == OTHER_DLL);

    // Ours on top, with MinHook (as hook() does).
    bool hooked = MH_Initialize() == MH_OK && MH_CreateHook(client, (void *)&ourDetour, (void **)&g_orig) == MH_OK &&
                  MH_EnableHook(client) == MH_OK;
    check("MinHook over the other DLL's jmp", hooked);
    g_other = 0;
    check("chained: ours, then theirs, then the client, once each", fn(21) == 43 && g_ours == 1 && g_other == 1);
    bool ok = true;
    for (int i = 0; i < 1000; i++) ok &= fn(i) == 2 * i + 1;
    check("1000 calls through both", ok && g_ours == 1001 && g_other == 1001);
    MH_DisableHook(client);
    check("ours off: theirs then the client", fn(21) == 42 && g_ours == 1001 && g_other == 1002);
    check("ours off: their jmp back in place", prologue::check(client, lo, k_srt, sizeof k_srt, lo, hi) == OTHER_DLL);
    MH_Uninitialize();

    printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "all passed", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
