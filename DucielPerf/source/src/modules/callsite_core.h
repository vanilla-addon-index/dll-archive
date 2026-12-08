// Call-site hooks: time a function by redirecting one `call rel32` to it
// instead of patching the function's prologue (framestats 0.9.7).
//
// Used for functions with a single caller whose prologue is (or may be)
// detoured by something else: ducielperf's own worldmarkers module detours
// 0x482EA0 with the same MinHook copy (one hook per address), and another
// DLL may have done the same to 0x4B1460. Patching the caller's call leaves
// the prologue alone: the call goes detour -> whatever the call pointed to
// (the client's function, or another DLL's prologue jump into its own detour)
// so every other hook keeps running.
//
//   on   the call points to the expected function (or, already redirected by
//        another DLL, somewhere else: we chain through that target) -> save
//        that target as the original and point the call at our detour
//   off  the call still points to our detour -> write the saved target back;
//        if somebody redirected it on top of ours, leave it (writing back
//        would remove their redirect) and keep calling through ours
//
// Pure logic on a byte pointer (`code` = where the call's bytes are, `site` =
// its address in the client) so it can be tested on a fake buffer
// (tests/test_callsite.cpp). The 4-byte write runs on the main thread, the
// only thread that executes these calls.
#pragma once

#include <stdint.h>
#include <string.h>

namespace callsite {

enum State {
    ORIGINAL, // call rel32 to the expected function
    OURS,     // call rel32 to our detour
    OTHER,    // call rel32 somewhere else (another DLL redirected it)
    UNKNOWN,  // not a call rel32
};

inline uintptr_t callTarget(const uint8_t *code, uintptr_t site) {
    int32_t rel;
    memcpy(&rel, code + 1, 4);
    return site + 5 + (uintptr_t)(intptr_t)rel;
}

inline State check(const uint8_t *code, uintptr_t site, uintptr_t expected, uintptr_t detour) {
    if (code[0] != 0xE8) return UNKNOWN;
    uintptr_t t = callTarget(code, site);
    if (t == expected) return ORIGINAL;
    if (t == detour) return OURS;
    return OTHER;
}

enum Result {
    OK,          // done (or already in the wanted state)
    CHAINED,     // on: the call already pointed elsewhere; we call that
    LEFT,        // off: redirected on top of ours, left as it is
    NOT_A_CALL,  // on: no `call rel32` at the site, nothing written
};

inline const char *resultText(Result r) {
    switch (r) {
    case OK: return "ok";
    case CHAINED: return "chained through another DLL's redirect";
    case LEFT: return "left on (another redirect on top of ours)";
    case NOT_A_CALL: return "no call rel32 at the call site";
    }
    return "?";
}

// write(code + 1, rel32_bytes, 4) does the protected write. *original holds
// the target the detour must call (set when switching on).
template <typename W>
Result set(uint8_t *code, uintptr_t site, bool on, uintptr_t expected, uintptr_t detour, uintptr_t *original,
           W write) {
    State s = check(code, site, expected, detour);
    if (on) {
        if (s == OURS) return OK;
        if (s == UNKNOWN) return NOT_A_CALL;
        uintptr_t t = callTarget(code, site);
        *original = t; // before the write: the detour may run right after it
        int32_t rel = (int32_t)(detour - (site + 5));
        write(code + 1, &rel, 4);
        return s == OTHER ? CHAINED : OK;
    }
    if (s != OURS) return s == UNKNOWN || s == OTHER ? LEFT : OK;
    int32_t rel = (int32_t)(*original - (site + 5));
    write(code + 1, &rel, 4);
    return OK;
}

} // namespace callsite
