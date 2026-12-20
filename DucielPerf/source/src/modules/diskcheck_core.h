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
#include <stdio.h>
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

// 1.2: the tally as one line for Logs\ducielperf_info.log, which keeps every session (the
// table in ducielperf.log is overwritten by each process). That log never has the account name
// nor a path outside the game folder: the wtf\account\<name> folders count as one,
// "wtf\account\*" (with their number), a folder on another drive as "(outside the game folder)".
// "<when>: N checks (F found) in T ms, U folders, S skipped (walkskip); <folder> <calls> <ms>, ..."
// with the `top` folders of most checks; at most `n` bytes, cut at a folder.
struct InfoItem {
    const char *label;
    uint32_t calls, folders;
    int64_t ticks;
};

inline void infoLabel(const char *key, const char **label, bool *merged) {
    *merged = true;
    if (strchr(key, ':')) *label = "(outside the game folder)";
    else if (!strncmp(key, "wtf\\account\\", 12)) *label = "wtf\\account\\*";
    else *label = key, *merged = false;
}

inline int formatInfoLine(const Tally &t, const char *when, long skipped, double ms_per_tick, int top, char *out,
                          size_t n) {
    if (!n) return 0;
    out[0] = 0;
    if (top > 16) top = 16;
    InfoItem best[16], merged[2] = {{"wtf\\account\\*", 0, 0, 0}, {"(outside the game folder)", 0, 0, 0}};
    int k = 0;
    auto offer = [&](const InfoItem &x) {
        if (top <= 0 || !x.calls) return;
        int j = k < top ? k++ : top;
        if (j == top && x.calls <= best[top - 1].calls) return;
        if (j == top) j = top - 1;
        while (j > 0 && best[j - 1].calls < x.calls) {
            best[j] = best[j - 1];
            j--;
        }
        best[j] = x;
    };
    for (int i = 0; i < SLOTS && t.e; i++) {
        const Entry &x = t.e[i];
        if (!x.key[0]) continue;
        const char *label;
        bool m;
        infoLabel(x.key, &label, &m);
        if (m) {
            InfoItem &g = merged[label[0] == '(' ? 1 : 0];
            g.calls += x.calls, g.ticks += x.ticks, g.folders++;
        } else {
            offer(InfoItem{label, x.calls, 1, x.ticks});
        }
    }
    offer(merged[0]);
    offer(merged[1]);
    int w = snprintf(out, n, "disk checks before %s: %u (%u found) in %.0f ms, %u%s folders, %ld skipped (walkskip)",
                     when, t.calls, t.found, t.ticks * ms_per_tick, t.used, t.other ? "+" : "", skipped);
    if (w < 0 || (size_t)w >= n) return (int)strlen(out);
    for (int i = 0; i < k; i++) {
        char item[160];
        int m = best[i].folders > 1
                    ? snprintf(item, sizeof item, "%s %s (%u) %u %.1f ms", i ? "," : ";", best[i].label,
                               best[i].folders, best[i].calls, best[i].ticks * ms_per_tick)
                    : snprintf(item, sizeof item, "%s %s %u %.1f ms", i ? "," : ";", best[i].label, best[i].calls,
                               best[i].ticks * ms_per_tick);
        if (m < 0 || (size_t)(w + m) >= n) break;
        memcpy(out + w, item, (size_t)m + 1);
        w += m;
    }
    return w;
}

} // namespace diskcheck
