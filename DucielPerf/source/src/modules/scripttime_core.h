// Script handler time in play (0.9.56; pure logic, tested by
// tests/test_scripttime.cpp). Used by perf_loadtime.cpp.
//
// Every frame script (OnEvent, OnUpdate, OnShow, OnClick...) runs through the
// client's script runner 0x702710, which fetches the function from the Lua
// registry. While `scripttime` is on, each run is charged to that function,
// keyed "<file>:<line where it is defined>", with exclusive time (scripts run
// from inside it, e.g. an OnShow from a :Show() in an OnEvent, count for
// themselves), number of runs and the slowest run. PerfLog used to get this
// by wrapping every handler in a Lua function; here it costs two clock reads
// and a lookup per run, and nothing while off.
//
// Lookups: a cache by Proto address (checked against its source string and
// line, since a collected function's address can come back) gives the entry;
// only a cache miss builds the key and looks it up by name.
#pragma once

#include <stdint.h>
#include <string.h>

namespace scripttime {

constexpr int CAP = 2048;    // functions tallied
constexpr int KEY = 112;     // "<file>:<line>"
constexpr int OWNER = 48;    // addon name
constexpr int OWNERS = 256;  // addons tallied
constexpr int CACHE = 8192;  // Proto cache slots (power of two)
constexpr int NAMES = 4096;  // key index slots (power of two, > CAP)
constexpr int DEPTH = 32;    // nested scripts tracked
constexpr int PROBE = 8;
constexpr int FTOUCH = 1024; // 0.9.65: functions tallied per frame (frameOn)

inline char lowerc(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c == '/' ? '\\' : c; }

// Lua chunk name -> short name, like luaO_chunkid: "@path" -> path without
// "Interface\AddOns\", "=name" -> name, code text -> [string "first line..."].
inline int chunkName(const char *src, char *out, int cap) {
    int m = 0;
    if (*src == '@' || *src == '=') {
        if (*src == '@') {
            const char *p = "interface\\addons\\";
            const char *s = src + 1;
            int i = 0;
            while (p[i] && lowerc(s[i]) == p[i]) i++;
            src = p[i] ? src + 1 : s + i;
        } else
            src++;
        size_t n = strlen(src);
        if (n > (size_t)cap - 1) src += n - (cap - 1), n = (size_t)cap - 1; // keep the end
        memcpy(out, src, n);
        return (int)n;
    }
    const char *pre = "[string \"";
    for (int i = 0; pre[i] && m < cap - 1; i++) out[m++] = pre[i];
    int start = m;
    while (*src && *src != '\n' && *src != '\r' && m < cap - 6 && m - start < 40) {
        char c = *src++;
        out[m++] = (unsigned char)c < 32 ? ' ' : c;
    }
    if (*src && m < cap - 5) out[m++] = '.', out[m++] = '.', out[m++] = '.'; // more after it
    if (m < cap - 2) out[m++] = '"', out[m++] = ']';
    return m;
}

inline uint32_t hashStr(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}
inline uint32_t hashPtr(const void *p) { return (uint32_t)(((uintptr_t)p >> 3) * 2654435761u); }

struct Entry {
    char key[KEY];
    int owner;        // index into owners, -1 when that table was full
    uint32_t calls;
    int64_t self, max; // exclusive time in all, slowest run (exclusive)
};
struct Owner {
    char name[OWNER];
    uint32_t calls;
    int64_t self;
};
struct Slot {
    const void *proto, *source;
    int line, entry;
};
struct Frame {
    int entry;
    int64_t start, child;
};

struct State {
    Entry e[CAP];
    int used;
    uint32_t dropped;     // runs of functions not tallied (table full)
    Owner o[OWNERS];
    int nowners;
    Slot cache[CACHE];
    int16_t names[NAMES]; // key index: entry + 1, 0 = empty
    Frame stack[DEPTH];
    int depth;
    uint32_t calls;       // all runs tallied
    int64_t total;        // all exclusive time (= time in outermost scripts)
    int worst;            // slowest single run since the last takeWorst, -1 none
    int64_t worstTicks;
    // 0.9.65 (benchmark spikes): with frameOn, each function's exclusive time in the current
    // frame too, for the functions run since frameClear (the first FTOUCH of them).
    bool frameOn;
    int64_t fself[CAP];
    uint32_t fcalls[CAP];
    int ftouched[FTOUCH];
    int nftouched;
    int64_t ftotal;       // all exclusive time this frame (also the functions not tallied)

    void clear() {
        used = 0, dropped = 0, nowners = 0, depth = 0, calls = 0, total = 0, worst = -1, worstTicks = 0;
        memset(cache, 0, sizeof cache);
        memset(names, 0, sizeof names);
        memset(fself, 0, sizeof fself);
        memset(fcalls, 0, sizeof fcalls);
        nftouched = 0, ftotal = 0;
    }
    // The current frame's tallies back to zero (0.9.65).
    void frameClear() {
        for (int i = 0; i < nftouched; i++) fself[ftouched[i]] = 0, fcalls[ftouched[i]] = 0;
        nftouched = 0, ftotal = 0;
    }
    // This frame's functions by exclusive time, most first (entry indices).
    int frameTop(int *out, int n) const {
        int k = 0;
        for (int t = 0; t < nftouched; t++) {
            int i = ftouched[t];
            int j = k < n ? k++ : n;
            if (j == n) {
                if (fself[i] <= fself[out[n - 1]]) continue;
                j = n - 1;
            }
            while (j > 0 && fself[out[j - 1]] < fself[i]) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = i;
        }
        return k;
    }
    // This frame's exclusive time per owner, added to ticks[OWNERS].
    void frameOwners(int64_t *ticks) const {
        for (int t = 0; t < nftouched; t++) {
            const Entry &x = e[ftouched[t]];
            if (x.owner >= 0) ticks[x.owner] += fself[ftouched[t]];
        }
    }
    // Counts back to zero; functions, owners and the cache are kept.
    void reset() {
        for (int i = 0; i < used; i++) e[i].calls = 0, e[i].self = 0, e[i].max = 0;
        for (int i = 0; i < nowners; i++) o[i].calls = 0, o[i].self = 0;
        calls = 0, total = 0, worst = -1, worstTicks = 0, dropped = 0;
    }

    int ownerIndex(const char *name) {
        if (!name || !*name) name = "(Blizzard UI)";
        for (int i = 0; i < nowners; i++)
            if (strcmp(o[i].name, name) == 0) return i;
        if (nowners >= OWNERS) return -1;
        Owner &w = o[nowners];
        size_t n = strlen(name);
        if (n >= (size_t)OWNER) n = OWNER - 1;
        memcpy(w.name, name, n);
        w.name[n] = 0;
        w.calls = 0, w.self = 0;
        return nowners++;
    }

    // The addon a function belongs to: the folder of its file when it is under
    // Interface\AddOns\ (the script record's owner word can be another addon:
    // pfQuest's handlers showed as pfUI's), else that owner word.
    static const char *ownerOf(const char *chars, const char *owner, char *buf) {
        if (!chars || *chars != '@') return owner;
        const char *p = "interface\\addons\\", *s = chars + 1;
        int i = 0;
        while (p[i] && lowerc(s[i]) == p[i]) i++;
        if (p[i]) return owner;
        s += i;
        int n = 0;
        while (s[n] && s[n] != '\\' && s[n] != '/' && n < OWNER - 1) n++;
        if (!s[n] || n == 0) return owner;
        memcpy(buf, s, (size_t)n);
        buf[n] = 0;
        return buf;
    }

    // The entry for a key, created on first use; -1 when the table is full.
    int byKey(const char *k, const char *owner) {
        uint32_t h = hashStr(k);
        for (int p = 0; p < NAMES; p++) {
            int16_t &s = names[(h + (uint32_t)p) & (NAMES - 1)];
            if (s == 0) {
                if (used >= CAP) return -1;
                Entry &x = e[used];
                strcpy(x.key, k);
                x.owner = ownerIndex(owner);
                x.calls = 0, x.self = 0, x.max = 0;
                s = (int16_t)(used + 1);
                return used++;
            }
            if (strcmp(e[s - 1].key, k) == 0) return s - 1;
        }
        return -1;
    }

    // The entry for a Lua function (its Proto, source TString, source chars
    // and line where it is defined); owner: the script's addon (null: Blizzard UI).
    int resolve(const void *proto, const void *source, const char *chars, int line, const char *owner) {
        uint32_t h = hashPtr(proto);
        Slot *free_ = nullptr;
        for (int p = 0; p < PROBE; p++) {
            Slot &s = cache[(h + (uint32_t)p) & (CACHE - 1)];
            if (s.proto == proto && s.source == source && s.line == line) return s.entry;
            if (!s.proto && !free_) free_ = &s;
        }
        char k[KEY];
        int m = chunkName(chars ? chars : "?", k, KEY - 12);
        k[m++] = ':';
        char num[12];
        int d = 0;
        unsigned v = line < 0 ? 0u : (unsigned)line;
        do num[d++] = (char)('0' + v % 10), v /= 10; while (v && d < 11);
        while (d) k[m++] = num[--d];
        k[m] = 0;
        char ob[OWNER];
        int i = byKey(k, ownerOf(chars, owner, ob));
        if (i < 0) return -1;
        Slot &s = free_ ? *free_ : cache[h & (CACHE - 1)]; // full run: replace the first
        s.proto = proto, s.source = source, s.line = line, s.entry = i;
        return i;
    }
    // Scripts that are not a Lua function (a C function, or none found).
    int other(const char *owner) { return byKey("(not a Lua function)", owner); }

    // One run: enter before, leave after (always paired, nesting allowed).
    void enter(int entry, int64_t t) {
        if (depth < DEPTH) {
            Frame &f = stack[depth];
            f.entry = entry, f.start = t, f.child = 0;
        }
        depth++;
    }
    void leave(int64_t t) {
        if (depth <= 0) return;
        if (--depth >= DEPTH) return;
        const Frame &f = stack[depth];
        int64_t run = t - f.start, self = run - f.child;
        if (depth > 0 && depth - 1 < DEPTH) stack[depth - 1].child += run;
        total += self;
        if (f.entry < 0) {
            dropped++;
            return;
        }
        calls++;
        Entry &x = e[f.entry];
        x.calls++;
        x.self += self;
        if (self > x.max) x.max = self;
        if (x.owner >= 0) o[x.owner].calls++, o[x.owner].self += self;
        if (self > worstTicks) worstTicks = self, worst = f.entry;
        if (frameOn) {
            ftotal += self;
            if (fcalls[f.entry] || nftouched < FTOUCH) {
                if (!fcalls[f.entry]) ftouched[nftouched++] = f.entry;
                fcalls[f.entry]++;
                fself[f.entry] += self;
            }
        }
    }
    // Slowest run since the last call (-1: none), then starts over.
    int takeWorst(int64_t *ticks) {
        int w = worst;
        *ticks = worstTicks;
        worst = -1, worstTicks = 0;
        return w;
    }
    // Entries by exclusive time, most first.
    int top(int *out, int n) const {
        int k = 0;
        for (int i = 0; i < used; i++) {
            int j = k < n ? k++ : n;
            if (j == n) {
                if (e[i].self <= e[out[n - 1]].self) continue;
                j = n - 1;
            }
            while (j > 0 && e[out[j - 1]].self < e[i].self) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = i;
        }
        return k;
    }
};

} // namespace scripttime
