// Two client hangs any text can trigger (pure logic, no game access; tested
// by tests/test_texthang.cpp, against the real WoW.exe code when it is found).
// Both found through benilla's list of 1.12.1 client bugs
// (github.com/samwhosung/benilla, docs/DEVIATIONS.md, MIT/Apache-2.0).
//
// 1. Edit box cursor step (0x77BB30, thiscall(from, steps, atomicLinks),
//    returns the byte offset moved by): the edit box keeps one dword per text
//    byte (E+0x330): token length in bits 0-15, class in bits 16-23 (0 = |c,
//    1 = |r, 4 = |H, 5 = |h...), "inside a link" in bit 31; only a token's
//    first byte has one, every other byte and the terminator are 0. One step
//    forward skips colour and link-open tokens (class 0 and 4) and, for
//    arrow keys, the inside of a link:
//
//      0x77BB56  cmp dword [ecx],0 ; jz 0x77BC78    end of text: return
//      0x77BB60  class = byte [ecx+2], len = word [ecx]; ecx += len*4
//      0x77BB84  jz 0x77BB60    class 0 (|c)
//      0x77BB89  jz 0x77BB60    class 4 (|H)
//      0x77BB96  jnz 0x77BB60   inside a link, not its |h
//
//    The end-of-text test sits before the loop, and the three skips jump back
//    past it. When the text ends right after a skipped token, the terminator
//    (class 0, length 0) is "skipped" again forever: SetText("|cffffffff") on
//    an edit box, then one RIGHT arrow (or a click past the end) freezes the
//    game. The three short jumps are pointed at 0x77BB56, which runs the
//    same loop with the end test first: the cursor stops at the end of the
//    text. Text that does not reach the end mid-skip runs exactly as before.
//
// 2. Grammar escapes (0x7716F0, fastcall(text), returns the text to show),
//    which FontString:SetText runs on every string (0x771D80): it looks for a
//    '|' followed by digits that SStrToInt (0x64AC60) reads as 1 or 2, runs
//    the matching rewrite (|1: Korean particles 0x771770, |2: French
//    articles 0x7719A0), and starts over on the result until none is left.
//    The rewrites only act on a literal "|1" / "|2" (not followed by another
//    digit), while the scan also takes "|01", "|001", "|02", "|4294967297"...
//    For those the rewrite changes nothing and the scan finds the same escape
//    again, forever: SetText("|01") on any FontString freezes the game.
//    Replaced by the same loop (the game's own scan helpers and rewrites)
//    that stops when a rewrite returns the text unchanged, as benilla does.
//    Text without '|' is returned at once, as the game's scan would.
#pragma once

#include <stdint.h>
#include <string.h>

namespace texthang {

// --- 1. Cursor step: byte patch ------------------------------------------------------

constexpr uint32_t ADDR_CURSOR_STEP = 0x77BB30;
constexpr uint32_t ADDR_CURSOR_END_TEST = 0x77BB56;
// cmp dword [ecx],0 ; jz near 0x77BC78 (the return)
const uint8_t k_end_test[] = {0x83, 0x39, 0x00, 0x0F, 0x84, 0x19, 0x01, 0x00, 0x00};

struct Jump {
    const char *name;
    uint32_t va;   // the 2-byte short jump
    uint8_t op;    // 0x74 jz / 0x75 jnz
    uint8_t orig;  // rel8 to 0x77BB60
};
const Jump k_jumps[] = {
    {"skip |c", 0x77BB84, 0x74, 0xDA},
    {"skip |H", 0x77BB89, 0x74, 0xD5},
    {"skip inside a link", 0x77BB96, 0x75, 0xC8},
};
constexpr int N_JUMPS = sizeof k_jumps / sizeof k_jumps[0];

// rel8 of a short jump at va that lands on the end test.
inline uint8_t newRel(uint32_t va) { return (uint8_t)(int8_t)(int32_t)(ADDR_CURSOR_END_TEST - (va + 2)); }
inline uint32_t target(uint32_t va, uint8_t rel) { return va + 2 + (int8_t)rel; }

enum State { ORIGINAL, PATCHED, OTHER };

// read(va, buf, len) copies client code.
template <class Read> State cursorCheck(Read read, int *bad = nullptr) {
    uint8_t end[sizeof k_end_test];
    read(ADDR_CURSOR_END_TEST, end, sizeof end);
    if (memcmp(end, k_end_test, sizeof end) != 0) {
        if (bad) *bad = -1;
        return OTHER;
    }
    bool all_orig = true, all_new = true;
    for (int i = 0; i < N_JUMPS; i++) {
        uint8_t b[2];
        read(k_jumps[i].va, b, 2);
        bool o = b[0] == k_jumps[i].op && b[1] == k_jumps[i].orig;
        bool n = b[0] == k_jumps[i].op && b[1] == newRel(k_jumps[i].va);
        if (!o && !n && bad) *bad = i;
        all_orig &= o;
        all_new &= n;
    }
    return all_orig ? ORIGINAL : all_new ? PATCHED : OTHER;
}

// Writes the three jumps, only if all hold the game's bytes. write(va, bytes, len).
template <class Read, class Write> bool cursorApply(Read read, Write write, int *bad = nullptr) {
    if (cursorCheck(read, bad) != ORIGINAL) return false;
    for (int i = 0; i < N_JUMPS; i++) {
        uint8_t b[2] = {k_jumps[i].op, newRel(k_jumps[i].va)};
        write(k_jumps[i].va, b, 2);
    }
    return true;
}

// --- 2. Grammar escapes: the loop, without the endless case --------------------------

constexpr uint32_t ADDR_GRAMMAR = 0x7716F0;
constexpr uint32_t ADDR_NEXT_CHAR = 0x41AAB0;  // fastcall(text, int *len): code point, -1 at the end
constexpr uint32_t ADDR_STR_TO_INT = 0x64AC60; // stdcall(text): SStrToInt
constexpr uint32_t ADDR_PASS_KOREAN = 0x771770; // fastcall(text): |1 rewrite (static buffer)
constexpr uint32_t ADDR_PASS_FRENCH = 0x7719A0; // fastcall(text): |2 rewrite (static buffer)
// push ebp; mov ebp,esp; push ecx; push esi; push edi; mov edi,ecx; lea edx,[ebp-4]
const uint8_t k_grammar_prologue[] = {0x55, 0x8B, 0xEC, 0x51, 0x56, 0x57, 0x8B, 0xF9, 0x8D, 0x55, 0xFC};

// The rewrites write at most 0xFFF bytes and the NUL.
constexpr size_t PASS_MAX = 0x1000;
// No real text needs more than a few passes (each removes an escape).
constexpr int MAX_PASSES = 64;

// The game's scan (0x7716F8-0x771742): 1 or 2 for the first escape to rewrite, 0 for none.
// next(p, &len) -> code point or -1; toInt(p) -> SStrToInt.
template <class Next, class ToInt> int firstEscape(const char *text, Next next, ToInt toInt) {
    const char *p = text;
    int len = 0;
    for (int c = next(p, &len); c != -1; c = next(p, &len)) {
        p += len;
        if (c != '|') continue;
        char b = *p;
        if (b == '|') {
            p++; // "||": skip the second
        } else if (b >= '0' && b <= '9') {
            int n = toInt(p);
            if (n == 1 || n == 2) return n;
        }
    }
    return 0;
}

struct Stats {
    uint32_t stopped; // texts where a rewrite changed nothing (the game would have hung)
};

// The whole of 0x7716F0, ending when a rewrite changes nothing. korean(text)
// / french(text) return the rewritten text (maybe in a static buffer that
// text itself points into, as in the game).
template <class Next, class ToInt, class Pass1, class Pass2>
const char *expand(const char *text, Next next, ToInt toInt, Pass1 korean, Pass2 french, Stats *st = nullptr) {
    if (!text || !strchr(text, '|')) return text;
    const char *cur = text;
    char prev[PASS_MAX];
    for (int i = 0; i < MAX_PASSES; i++) {
        int kind = firstEscape(cur, next, toInt);
        if (!kind) return cur;
        size_t n = strlen(cur);
        bool kept = n < sizeof prev; // a longer text cannot come back unchanged (output <= 0xFFF bytes)
        if (kept) memcpy(prev, cur, n + 1);
        const char *out = kind == 1 ? korean(cur) : french(cur);
        if (!out) return cur;
        if (kept && strcmp(out, prev) == 0) {
            if (st) st->stopped++;
            return out;
        }
        cur = out;
    }
    if (st) st->stopped++;
    return cur;
}

} // namespace texthang
