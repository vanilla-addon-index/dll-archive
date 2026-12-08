// Texture decode buffer guard (pure logic, no game access; tested by
// tests/test_texbuf.cpp against the real WoW.exe when it is found).
//
// Crash "ACCESS_VIOLATION at 0x4492E5 / 0x5A87F1, writing" (seen 3 times on
// 2026-11-29, a player with ducielperf 0.9.65 and an older ClassicAPI.dll):
//   The client decodes textures (TGA 0x4491F0, BLP 0x5A8430 and 0x4489A0)
//   into one shared buffer, [0xB05D14], allocated once at startup (0x448BD0)
//   for a 512x512 32-bit image with its mip chain:
//     0x448BDC  push 0x200          height
//     0x448BE1  mov edx,0x200       width
//     0x448BE6  mov ecx,2           format (32-bit)
//     0x448BEB  call 0x5A4B80       bytes for that image (pointer table + mips)
//     0x448BF1  call SMemAlloc      -> 0x448BFB mov [0xB05D14],eax
//   Nothing checks that a texture fits: a larger one is written past the end
//   of the buffer (the three dumps fault on the first page after it).
//   ClassicAPI grows the buffer for large BLPs (it hooks 0x5A8430 and patches
//   the two 0x200 above), but not on the TGA path, and older builds of it not
//   reliably on the BLP path either.
//
// Every decode into an existing buffer first lays out the mip chain there
// with 0x5A4BB0 (fastcall(format, width; height, buffer), ret 8): a table of
// one pointer per mip level at the start of the buffer, then the mips. The
// decoders and the texture callbacks (0x44A298, 0x448920) then reach the
// pixels only through that table. So when the image does not fit, the guard
// lays it out in a buffer of its own that is large enough and copies only the
// table (at most 13 pointers for 4096x4096) into the shared buffer: the
// client writes and reads the pixels there instead.
//
// The capacity is read from the two immediates above, which ClassicAPI updates
// when it grows the buffer, so the guard does nothing while ClassicAPI's
// buffer is big enough. The spare buffer is used the way the shared one is:
// its content is only valid until the next decode, so the next decode that
// fits frees it.
#pragma once

#include <stdint.h>
#include <string.h>

namespace texbuf {

constexpr uint32_t ADDR_LAYOUT = 0x5A4BB0;  // fastcall(fmt, w; h, buf), ret 8
constexpr uint32_t ADDR_SIZE = 0x5A4B80;    // fastcall(fmt, w; h) -> bytes (table + mips), ret 4
constexpr uint32_t ADDR_MIPS = 0x5A4AC0;    // ecx=w, edx=h -> number of mip levels (registers only)
constexpr uint32_t ADDR_SHARED = 0xB05D14;  // the shared decode buffer
constexpr uint32_t ADDR_ALLOC = 0x448BDC;   // its allocation (bytes checked below)
constexpr uint32_t ADDR_CAP_H = 0x448BDD;   // push imm32: height the buffer holds
constexpr uint32_t ADDR_CAP_W = 0x448BE2;   // mov edx,imm32: width
constexpr uint32_t CAP_FORMAT = 2;          // mov ecx,2

// Largest texture side the guard takes on (4096x4096 32-bit with mips: 85 MB).
// Larger sides would also overflow the client's 32-bit size arithmetic.
constexpr uint32_t MAX_SIDE = 4096;
// Sides above this make the client's size of the capacity meaningless; such a
// buffer (only another DLL would make one) holds anything up to MAX_SIDE.
constexpr uint32_t MAX_CAP_SIDE = 16384;

// 0x5A4BB0: push ebp; mov ebp,esp; sub esp,8; push ebx; mov eax,edx; mov edx,[ebp+8]
const uint8_t k_layout_prologue[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x53, 0x8B, 0xC2, 0x8B, 0x55, 0x08};

// 0x448BDC..0x448BFF without the two immediates (other DLLs change them) and
// the rel32 calls' targets checked separately.
struct AllocByte {
    uint32_t va;
    uint8_t b;
};
const AllocByte k_alloc_bytes[] = {
    {0x448BDC, 0x68},                                                                  // push imm32 (height)
    {0x448BE1, 0xBA},                                                                  // mov edx,imm32 (width)
    {0x448BE6, 0xB9}, {0x448BE7, 0x02}, {0x448BE8, 0x00}, {0x448BE9, 0x00}, {0x448BEA, 0x00}, // mov ecx,2
    {0x448BEB, 0xE8},                                                                  // call 0x5A4B80
    {0x448BFB, 0xA3}, {0x448BFC, 0x14}, {0x448BFD, 0x5D}, {0x448BFE, 0xB0}, {0x448BFF, 0x00}, // mov [0xB05D14],eax
};
constexpr int N_ALLOC_BYTES = sizeof k_alloc_bytes / sizeof k_alloc_bytes[0];

inline int32_t rel32(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, 4);
    return v;
}

// read(va, buf, len) copies client code. True when the layout function and the
// shared buffer's allocation are the client's (immediates aside).
template <class Read> bool codeMatches(Read read, const char **bad = nullptr) {
    uint8_t pro[sizeof k_layout_prologue];
    read(ADDR_LAYOUT, pro, sizeof pro);
    if (memcmp(pro, k_layout_prologue, sizeof pro) != 0) {
        if (bad) *bad = "layout function 0x5A4BB0";
        return false;
    }
    for (int i = 0; i < N_ALLOC_BYTES; i++) {
        uint8_t b;
        read(k_alloc_bytes[i].va, &b, 1);
        if (b != k_alloc_bytes[i].b) {
            if (bad) *bad = "shared buffer allocation 0x448BDC";
            return false;
        }
    }
    uint8_t call[4];
    read(0x448BEC, call, 4);
    if (0x448BF0 + rel32(call) != (int32_t)ADDR_SIZE) {
        if (bad) *bad = "size call at 0x448BEB";
        return false;
    }
    return true;
}

enum Action {
    PASS,    // not the shared buffer, or it fits: the client's layout as is
    SPARE,   // lay out in the spare buffer, table copied into the shared one
    TOO_BIG, // does not fit and is larger than the guard takes on: left to the client
};

// size(fmt, w, h) is the client's 0x5A4B80. *need gets the bytes the image
// takes (SPARE only).
template <class Size>
Action decide(uint32_t fmt, uint32_t w, uint32_t h, uint32_t buf, uint32_t shared, uint32_t cap_w, uint32_t cap_h,
              Size size, uint32_t *need) {
    if (buf == 0 || buf != shared) return PASS;
    if (w == 0 || h == 0) return PASS; // the client treats 0 as 1
    if (cap_w > MAX_CAP_SIDE || cap_h > MAX_CAP_SIDE) return w <= MAX_SIDE && h <= MAX_SIDE ? PASS : TOO_BIG;
    // Both sides at most 16384 here and below: the client's sizes do not wrap.
    if (w > MAX_SIDE || h > MAX_SIDE) return TOO_BIG;
    uint32_t cap = size(CAP_FORMAT, cap_w, cap_h);
    uint32_t n = size(fmt, w, h);
    if (n <= cap) return PASS;
    *need = n;
    return SPARE;
}

// SPARE: layout(fmt, w, h, buf) and mips(w, h) are the client's 0x5A4BB0 and
// 0x5A4AC0; spare holds at least *need bytes. The table that lands in buf
// points into spare.
template <class Layout, class Mips>
void layoutInSpare(uint32_t fmt, uint32_t w, uint32_t h, uint32_t buf, uint8_t *spare, Layout layout, Mips mips) {
    layout(fmt, w, h, (uint32_t)(uintptr_t)spare);
    memcpy((void *)(uintptr_t)buf, spare, mips(w, h) * 4);
}

} // namespace texbuf
