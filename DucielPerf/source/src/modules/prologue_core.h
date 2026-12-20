// A client function's first bytes before we detour it (1.2).
//
// Our prologue hooks check the function's first bytes first, so as not to
// detour a function that is not the one we expect. Another DLL may have
// detoured it before us (14 Dec 2026: 0x648A30 by ClassicAPI, nampower 5 and
// UnitXP v94; 0x4BBEC0 by nampower 5): its first bytes are then a
// `jmp rel32` (E9) to that DLL's code, outside WoW.exe, the rest padding
// (int3/nop) up to the end of the instructions it moved, then the client's
// bytes. Our MinHook copies that jump into its trampoline, so our detour
// runs first and calls theirs, which calls the client's code: the two chain,
// in either load order (when they come after us, their jump goes to ours).
//
// Pure logic on a byte pointer (tests/test_prologue.cpp).
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

namespace prologue {

enum State {
    CLIENT,    // the expected bytes
    OTHER_DLL, // jmp rel32 out of the client's image, then padding and the client's bytes
    CHANGED,   // anything else: not hooked
};

inline uintptr_t jmpTarget(const uint8_t *code, uintptr_t at) {
    int32_t rel;
    memcpy(&rel, code + 1, 4);
    return at + 5 + (uintptr_t)(intptr_t)rel;
}

// `code` = where the bytes are (the function itself outside tests), `at` = its
// address; [img_lo, img_hi) = the client's image (WoW.exe).
inline State check(const uint8_t *code, uintptr_t at, const uint8_t *expected, size_t n, uintptr_t img_lo,
                   uintptr_t img_hi) {
    if (memcmp(code, expected, n) == 0) return CLIENT;
    if (n < 5 || code[0] != 0xE9) return CHANGED;
    const uintptr_t t = jmpTarget(code, at);
    if (t >= img_lo && t < img_hi) return CHANGED; // a jump inside the client: not a DLL's detour
    // After the 5 bytes: padding where the moved instructions ended past them,
    // then the client's bytes up to n.
    size_t i = 5;
    while (i < n && code[i] != expected[i] && (code[i] == 0xCC || code[i] == 0x90)) i++;
    return memcmp(code + i, expected + i, n - i) == 0 ? OTHER_DLL : CHANGED;
}

// The function at `at` in the running client, against WoW.exe's image.
inline State checkClient(uintptr_t at, const uint8_t *expected, size_t n) {
    const uint8_t *b = (const uint8_t *)GetModuleHandleA(nullptr);
    const uintptr_t size = *(const uint32_t *)(b + *(const uint32_t *)(b + 0x3C) + 0x50); // SizeOfImage
    return check((const uint8_t *)at, at, expected, n, (uintptr_t)b, (uintptr_t)b + size);
}

// "0x68CE2484 (ClassicAPI.dll+0x12484)" or "0x18AE0000" (not in a DLL: a stub of
// some DLL's hook), for the log line of an OTHER_DLL prologue.
inline const char *describe(uintptr_t a, char *out, size_t cap) {
    HMODULE m = nullptr;
    char path[MAX_PATH];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)a, &m) &&
        GetModuleFileNameA(m, path, sizeof path)) {
        const char *f = strrchr(path, '\\');
        snprintf(out, cap, "0x%08X (%s+0x%X)", (unsigned)a, f ? f + 1 : path, (unsigned)(a - (uintptr_t)m));
    } else {
        snprintf(out, cap, "0x%08X", (unsigned)a);
    }
    return out;
}

} // namespace prologue
