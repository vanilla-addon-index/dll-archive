// Plain-text string.gsub / string.gfind (pure logic, no game access; tested
// against the real Lua 5.0.3 string library by tests/test_strlit.cpp).
//
// Lua 5.0 always runs its pattern matcher, even for a pattern without any
// special character: gsub(s, ",", "") tries the matcher at every position of
// s. When the pattern is plain text the result is a substring search and
// replace, done here in one pass. Idea from wow_turbo
// (github.com/athei/wow-mods, MIT); written against Lua 5.0.3's lstrlib.c.
//
// Plain pattern: no character of "^$*+?.([%-" (Lua's SPECIALS) nor ')',
// which the matcher reads as the end of a capture (an error without one).
// The client takes the pattern as a C string (luaL_checkstring), so it ends
// at its first zero byte: callers pass strlen(pattern).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace strlit {

inline bool isPlain(const char *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        switch (p[i]) {
        case '^': case '$': case '*': case '+': case '?': case '.': case '(': case ')': case '[': case '%': case '-':
            return false;
        default: break;
        }
    }
    return true;
}

// First occurrence of p (pn >= 1) in s[from, sn), or -1.
inline ptrdiff_t find(const char *s, size_t sn, size_t from, const char *p, size_t pn) {
    if (from > sn || pn > sn - from) return -1;
    const char *end = s + (sn - pn) + 1; // last possible start + 1
    for (const char *q = s + from; q < end;) {
        q = (const char *)memchr(q, (unsigned char)p[0], (size_t)(end - q));
        if (!q) return -1;
        if (pn == 1 || memcmp(q + 1, p + 1, pn - 1) == 0) return q - s;
        q++;
    }
    return -1;
}

// Growable output buffer (malloc'd; kept between calls by its owner).
struct Buf {
    char *data = nullptr;
    size_t len = 0, cap = 0;
    bool failed = false;
    bool reserve(size_t n) {
        if (n <= cap) return true;
        size_t c = cap ? cap : 256;
        while (c < n) c *= 2;
        char *d = (char *)realloc(data, c);
        if (!d) {
            failed = true;
            return false;
        }
        data = d;
        cap = c;
        return true;
    }
    void add(const char *s, size_t n) {
        if (failed || !n || !reserve(len + n)) return;
        memcpy(data + len, s, n);
        len += n;
    }
};

// gsub(s, p, r) with a plain pattern (pn >= 1) and a replacement without '%':
// out receives the result, the return value is the number of replacements
// (Lua's second result). Non-overlapping, left to right, like the matcher.
inline uint32_t gsub(const char *s, size_t sn, const char *p, size_t pn, const char *r, size_t rn, Buf &out) {
    out.len = 0;
    out.failed = false;
    uint32_t n = 0;
    size_t at = 0;
    for (;;) {
        ptrdiff_t q = find(s, sn, at, p, pn);
        if (q < 0) break;
        out.add(s + at, (size_t)q - at);
        out.add(r, rn);
        n++;
        at = (size_t)q + pn;
    }
    out.add(s + at, sn - at);
    return n;
}

} // namespace strlit
