// Glyph cache pages 4x taller (pure logic, no game access; tested by
// tests/test_glyphcache.cpp against the real WoW.exe when it is found).
//
// Each font caches its rendered letters on at most 8 textures ("pages") of
// 256x256 texels, filled shelf by shelf (one row of cells per text height).
// A busy scene (many long names, several fonts and sizes) fills them, and
// then:
//   - each new letter evicts the least recently used one, which marks every
//     string on that page for rebuild: text is laid out and uploaded again
//     and again, frame after frame;
//   - the evict path retries a single freed row, so the lookup sometimes
//     fails. A failed letter is left out when the string is measured but is
//     usually still drawn, so centred text (names over heads) shifts
//     sideways by half its width, and now and then a letter is missing.
// Pages 256 wide and 1024 tall hold 4x as many letters, which a crowd's
// working set fits. Idea from wow_turbo (github.com/athei/wow-mods, MIT),
// which replaces the six functions below; here only their page-size
// constants are changed, in place:
//
//   0x5CF360 GlyphCachePage::SetRowHeight  rows = 0x100 / cellHeight -> 0x400 / cellHeight
//                                         (each row's free width stays 0x100)
//   0x5CF4D0 GlyphCachePage::CreateTexture texture 256x256 -> 256x1024 (width in ecx,
//                                         height in edx; the tail is rewritten in its
//                                         own padding to load two different values)
//   0x5CF520 GlyphCache texture callback  returns the staging buffer: the client's
//                                         static 256x256x2 one (0xC2BA48) -> ours
//   0x5CF5F0 GlyphCachePage::RefreshNode  copies a letter into that buffer -> ours
//                                         (row pitch 0x200 bytes unchanged)
//   0x5CFC50 GlyphCachePage::FlushDirty   dirty rectangle bottom 0x100 -> 0x400
//   0x5C7F80 CGxFont::SetGlyphTexCoords   V coordinates * 1/256 -> * 1/1024 (U stays
//                                         1/256; the 1/256 constant at 0x80A8AC is
//                                         shared with other code, so the two V
//                                         multiplies are pointed at our own 1/1024)
//
// The width stays 256: the letter copy routines (0x5CF310) and the row
// addressing hard-code a 0x200-byte pitch. 0xC2BA48 is referenced only by the
// two sites above (checked over the whole executable).
//
// The pages must all be of one size, so the patch is applied before the game
// creates any (at DLL load, before the graphics device exists) and never
// removed. All sites are checked first; if any one differs (another DLL, a
// different build), nothing is written.
#pragma once

#include <stdint.h>
#include <string.h>

namespace glyphcache {

constexpr uint32_t PAGE_W = 0x100;            // texels, unchanged
constexpr uint32_t PAGE_H = 0x400;            // texels, game: 0x100
constexpr uint32_t PITCH = PAGE_W * 2;        // bytes per row (16-bit texels)
constexpr uint32_t STAGING_SIZE = PITCH * PAGE_H; // 512 KB (game: 128 KB)

constexpr uint32_t ADDR_TEX_CREATE = 0x58AA30; // fastcall(width, height; fmt, flags, arg, callback, out)

constexpr int MAX_LEN = 31;
struct Site {
    const char *name;
    uint32_t va;
    uint8_t len;
    uint8_t orig[MAX_LEN];
};

// clang-format off
const Site k_sites[] = {
    // mov eax,0x100; div dword [ebp+0xc]
    {"SetRowHeight rows", 0x5CF373, 8, {0xB8, 0x00, 0x01, 0x00, 0x00, 0xF7, 0x75, 0x0C}},
    // mov edx,0x100; push 2; mov ecx,edx; call 0x58AA30; pop esi; pop ebp; ret 4; 12 x nop
    {"CreateTexture size", 0x5CF501, 31,
     {0xBA, 0x00, 0x01, 0x00, 0x00, 0x6A, 0x02, 0x8B, 0xCA, 0xE8, 0x21, 0xB5, 0xFB, 0xFF, 0x5E, 0x5D,
      0xC2, 0x04, 0x00, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90}},
    // mov dword [eax],0xC2BA48
    {"texture callback buffer", 0x5CF594, 6, {0xC7, 0x00, 0x48, 0xBA, 0xC2, 0x00}},
    // lea edx,[esi*2+0xC2BA48]
    {"RefreshNode buffer", 0x5CF61B, 7, {0x8D, 0x14, 0x75, 0x48, 0xBA, 0xC2, 0x00}},
    // push 0x100 (bottom); push 0x100 (right)
    {"FlushDirty rect", 0x5CFC62, 10, {0x68, 0x00, 0x01, 0x00, 0x00, 0x68, 0x00, 0x01, 0x00, 0x00}},
    // fmul dword [0x80A8AC] (V of the top edge)
    {"SetGlyphTexCoords V top", 0x5C7FAF, 6, {0xD8, 0x0D, 0xAC, 0xA8, 0x80, 0x00}},
    // fmul dword [0x80A8AC] (V of the bottom edge)
    {"SetGlyphTexCoords V bottom", 0x5C7FD7, 6, {0xD8, 0x0D, 0xAC, 0xA8, 0x80, 0x00}},
};
// clang-format on
constexpr int N_SITES = sizeof k_sites / sizeof k_sites[0];

inline void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

// New bytes for site i (k_sites[i].len of them). staging = address of a
// STAGING_SIZE buffer, vscale = address of a float holding 1/PAGE_H.
inline void build(int i, uint32_t staging, uint32_t vscale, uint8_t *out) {
    const Site &s = k_sites[i];
    memcpy(out, s.orig, s.len);
    switch (i) {
    case 0: put32(out + 1, PAGE_H); break;
    case 1: {
        static const uint8_t tail[] = {
            0xBA, 0, 0, 0, 0,    // mov edx,PAGE_H   (height)
            0x6A, 0x02,          // push 2
            0xB9, 0, 0, 0, 0,    // mov ecx,PAGE_W   (width)
            0xE8, 0, 0, 0, 0,    // call 0x58AA30
            0x5E, 0x5D,          // pop esi; pop ebp
            0xC2, 0x04, 0x00,    // ret 4
        };
        memset(out, 0x90, s.len);
        memcpy(out, tail, sizeof tail);
        put32(out + 1, PAGE_H);
        put32(out + 8, PAGE_W);
        put32(out + 13, ADDR_TEX_CREATE - (s.va + 17)); // rel32 from the next instruction
        break;
    }
    case 2: put32(out + 2, staging); break;
    case 3: put32(out + 3, staging); break;
    case 4: put32(out + 1, PAGE_H); break; // the first push is the bottom edge
    case 5:
    case 6: put32(out + 2, vscale); break;
    }
}

enum State { ORIGINAL, PATCHED, OTHER };

// read(va, buf, len) copies client code. ORIGINAL when every site holds the
// game's bytes, PATCHED when every site holds build()'s, else OTHER.
template <class Read> State check(Read read, uint32_t staging, uint32_t vscale, int *bad_site = nullptr) {
    bool all_orig = true, all_new = true;
    for (int i = 0; i < N_SITES; i++) {
        uint8_t cur[MAX_LEN], want[MAX_LEN];
        read(k_sites[i].va, cur, k_sites[i].len);
        build(i, staging, vscale, want);
        bool o = memcmp(cur, k_sites[i].orig, k_sites[i].len) == 0;
        bool n = memcmp(cur, want, k_sites[i].len) == 0;
        if (!o && !n && bad_site && *bad_site < 0) *bad_site = i;
        all_orig &= o;
        all_new &= n;
    }
    return all_orig ? ORIGINAL : all_new ? PATCHED : OTHER;
}

// Writes every site, only if all hold the game's bytes. write(va, bytes, len).
template <class Read, class Write>
bool apply(Read read, Write write, uint32_t staging, uint32_t vscale, int *bad_site = nullptr) {
    if (bad_site) *bad_site = -1;
    if (check(read, staging, vscale, bad_site) != ORIGINAL) return false;
    for (int i = 0; i < N_SITES; i++) {
        uint8_t b[MAX_LEN];
        build(i, staging, vscale, b);
        write(k_sites[i].va, b, k_sites[i].len);
    }
    return true;
}

} // namespace glyphcache
