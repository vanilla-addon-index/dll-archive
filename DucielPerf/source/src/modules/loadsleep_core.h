// Loading-screen Sleep(1) patches (see docs/loading-screen-analysis.md).
//
// Two call sites of OsSleep (0x429D50, __fastcall, ECX = ms), both
// `mov ecx,1 / call 0x429D50`:
//
// loadsleep: the async file-loader thread (0x443360), after every file:
//   0x4434D2  B9 01 00 00 00   mov ecx,1
//   0x4434D7  E8 74 68 FE FF   call 0x429D50   ; Sleep(1)
//
// loadwait: the main thread's "wait for all async loads" loop (0x443D30,
// the loading screen), once per poll:
//   0x443DE1  B9 01 00 00 00   mov ecx,1
//   0x443DE6  E8 65 5F FE FF   call 0x429D50   ; Sleep(1), returns to 0x443DEB
//
// Patching the immediate to 0 makes it Sleep(0). Pure logic on a byte
// pointer so it can be tested on a fake buffer (tests/test_loadsleep.cpp).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace loadsleep {

constexpr size_t LEN = 10;

constexpr uintptr_t ADDR = 0x4434D2;
// Byte 1 is the sleep duration: 1 = client's original, 0 = patched.
constexpr uint8_t k_code[LEN] = {0xB9, 0x01, 0x00, 0x00, 0x00, 0xE8, 0x74, 0x68, 0xFE, 0xFF};

constexpr uintptr_t WAIT_ADDR = 0x443DE1;
constexpr uint8_t k_wait_code[LEN] = {0xB9, 0x01, 0x00, 0x00, 0x00, 0xE8, 0x65, 0x5F, 0xFE, 0xFF};

enum State { ORIGINAL, PATCHED, UNKNOWN };

inline State check(const uint8_t *p, const uint8_t *k = k_code) {
    for (size_t i = 0; i < LEN; i++)
        if (i != 1 && p[i] != k[i]) return UNKNOWN;
    if (p[1] == 1) return ORIGINAL;
    if (p[1] == 0) return PATCHED;
    return UNKNOWN;
}

// on = Sleep(0). Writes only byte 1 (one byte: atomic for the thread that
// runs it, which only reads it), and only when the code is the client's
// (either state). write(addr, value) does the protected write. Returns false
// (and writes nothing) when the bytes are not the client's.
template <typename W>
bool set(uint8_t *p, bool on, W write, const uint8_t *k = k_code) {
    if (check(p, k) == UNKNOWN) return false;
    uint8_t want = on ? 0 : 1;
    if (p[1] != want) write(p + 1, want);
    return true;
}

} // namespace loadsleep
