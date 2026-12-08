// Literal prefilter for Lua 5.0 patterns (pure logic, no game access).
// Shared by perf_strings.cpp and tests/test_prefilter.cpp.
//
// prefilterRejects(subject, pattern) returns true only if the pattern
// provably cannot match: it extracts the longest run of characters that any
// match must contain contiguously, and checks that run is absent from the
// subject. Anything it does not fully understand ends the scan early (a
// shorter run only weakens filtering, it never causes a wrong answer).
#pragma once

#include <stddef.h>
#include <string.h>

namespace prefilter {

constexpr size_t MIN_LITERAL_LEN = 4; // shorter runs are found too often to pay off

// Longest required literal run; returns its length, start in *start.
// `anchored`: whether a leading '^' is an anchor. True for string.find and
// string.gsub; false for string.gfind, whose matcher treats '^' as an
// ordinary (quantifiable) character.
inline size_t longestLiteral(const char *p, size_t n, size_t *start, bool anchored) {
    size_t best_start = 0, best_len = 0, cur_start = 0, cur_len = 0;
    auto endRun = [&]() {
        if (cur_len > best_len) {
            best_start = cur_start;
            best_len = cur_len;
        }
        cur_len = 0;
    };
    size_t i = (anchored && n > 0 && p[0] == '^') ? 1 : 0;
    while (i < n) {
        char c = p[i];
        size_t item = 1;
        bool literal = true;
        if (c == '(' || c == ')') { // capture delimiters: zero width
            endRun();
            i++;
            continue;
        } else if (c == '.' || c == '$') {
            literal = false;
        } else if (c == '[') { // character set
            size_t j = i + 1;
            if (j < n && p[j] == '^') j++;
            if (j < n && p[j] == ']') j++; // leading ] is literal
            while (j < n && p[j] != ']') {
                if (p[j] == '%' && j + 1 < n) j++;
                j++;
            }
            if (j >= n) break; // unbalanced
            literal = false;
            item = j + 1 - i;
        } else if (c == '%') {
            if (i + 1 >= n) break;
            char e = p[i + 1];
            if (e == 'b' || e == 'B' || e == 'f' || e == 'F') break; // %b / %f
            literal = false;
            item = 2;
        } else if (c == ']') {
            break;
        }

        size_t next = i + item;
        char q = next < n ? p[next] : 0;
        bool quant = q == '+' || q == '*' || q == '-' || q == '?';

        if (literal) {
            if (quant && q != '+') {
                endRun(); // optional
            } else {
                if (cur_len == 0) cur_start = i;
                cur_len++;
                if (quant) endRun(); // '+': required, but repeats may follow
            }
        } else {
            endRun();
        }
        i = next + (quant ? 1 : 0);
    }
    endRun();
    *start = best_start;
    return best_len;
}

inline bool contains(const char *s, size_t n, const char *lit, size_t m) {
    if (m == 0) return true;
    if (m > n) return false;
    const char *end = s + (n - m) + 1;
    for (const char *q = s; q < end;) {
        q = (const char *)memchr(q, lit[0], (size_t)(end - q));
        if (!q) return false;
        if (memcmp(q, lit, m) == 0) return true;
        q++;
    }
    return false;
}

inline bool prefilterRejects(const char *s, size_t sn, const char *p, size_t pn, bool anchored) {
    if (sn == 0 || pn == 0) return false;
    size_t start;
    size_t len = longestLiteral(p, pn, &start, anchored);
    if (len < MIN_LITERAL_LEN) return false;
    return !contains(s, sn, p + start, len);
}

} // namespace prefilter
