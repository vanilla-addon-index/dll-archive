// Per-folder tally of the client's disk checks (pure logic; tested by
// tests/test_diskcheck.cpp). Used by perf_diskcheck.cpp.
//
// 0x646D90 ("is this file on disk", a stat()) is called only for loose files.
// At start-up it checks some 22,000 existing files in one frame, 0.4-1.2 s on
// the login screen (docs/freeze-triage.md). To find out which ones, each check
// is counted under its folder: the path with the game folder removed, letters
// lowercased, '/' read as '\', cut to its first three folders
// ("interface\addons\pfui"). Files directly in the game folder count as ".".
#pragma once

#include <stdint.h>
#include <string.h>

namespace diskcheck {

constexpr int DEPTH = 3;      // folders kept in a key
constexpr int KEY_MAX = 96;   // bytes, with the terminator; longer keys are cut
constexpr int SLOTS = 1024;   // folders tallied; checks in more folders go to `other`

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c == '/' ? '\\' : c; }

// base: the game folder, lowercased, '\'-separated, ending in '\' (or empty).
inline void folderKey(const char *path, const char *base, char *out) {
    const char *p = path;
    size_t bl = strlen(base);
    if (bl) {
        size_t i = 0;
        while (i < bl && p[i] && lower(p[i]) == base[i]) i++;
        if (i == bl) p += bl;
    }
    while (*p == '\\' || *p == '/') p++;
    // Directory part only: up to the last separator.
    const char *last = nullptr;
    for (const char *q = p; *q; q++)
        if (*q == '\\' || *q == '/') last = q;
    int n = 0, depth = 0;
    if (last) {
        for (const char *q = p; q < last && n < KEY_MAX - 1; q++) {
            char c = lower(*q);
            if (c == '\\' && ++depth == DEPTH) break;
            if (c == '\\' && n && out[n - 1] == '\\') continue; // "a\\b" -> "a\b"
            out[n++] = c;
        }
    }
    if (!n) out[n++] = '.';
    out[n] = 0;
}

struct Entry {
    char key[KEY_MAX];
    uint32_t calls;
    uint32_t found; // calls that returned "exists"
    int64_t ticks;  // time inside the check
};

struct Tally {
    Entry *e; // SLOTS entries, zeroed
    uint32_t used, calls, found, other;
    int64_t ticks;

    static uint32_t hash(const char *k) {
        uint32_t h = 2166136261u;
        for (; *k; k++) h = (h ^ (uint8_t)*k) * 16777619u;
        return h;
    }
    void add(const char *key, bool exists, int64_t t) {
        calls++;
        found += exists;
        ticks += t;
        for (uint32_t i = hash(key) & (SLOTS - 1), probes = 0; probes < (uint32_t)SLOTS;
             i = (i + 1) & (SLOTS - 1), probes++) {
            Entry &x = e[i];
            if (!x.key[0]) {
                if (used >= SLOTS / 4 * 3) break; // keep probes short: the rest goes to other
                strcpy(x.key, key);
                used++;
            } else if (strcmp(x.key, key) != 0) {
                continue;
            }
            x.calls++;
            x.found += exists;
            x.ticks += t;
            return;
        }
        other++;
    }
    // The n folders with the most calls, most first; returns how many were written.
    int top(const Entry **out, int n) const {
        int k = 0;
        for (int i = 0; i < SLOTS; i++) {
            if (!e[i].key[0]) continue;
            int j = k < n ? k++ : n;
            if (j == n && e[i].calls <= out[n - 1]->calls) continue;
            if (j == n) j = n - 1;
            while (j > 0 && out[j - 1]->calls < e[i].calls) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = &e[i];
        }
        return k;
    }
    void clear() {
        memset(e, 0, sizeof(Entry) * SLOTS);
        used = calls = found = other = 0;
        ticks = 0;
    }
};

} // namespace diskcheck
