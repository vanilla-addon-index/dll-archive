// UI load time by addon and file (0.9.49; pure logic, tested by
// tests/test_loadtime.cpp). Used by perf_loadtime.cpp.
//
// A login or /reload spends 6-16 s before the world shows (the info log's
// "UI load" line), most of it compiling and running addon files under the
// loading screen. This tells where the time goes:
//
//   addon load   0x51F240 __fastcall(name, flag, arg), ret 4: one addon's TOC
//                files, Bindings.xml and SavedVariables; calls itself for
//                dependencies, so each addon gets its own (self) time.
//   file         0x704BC0 __fastcall(path, ?, status), ret 4: one .lua file
//                (TOC entries, <Script file>, SavedVariables): read, compile,
//                run.
//   compile      0x6F5690 luaL_loadbuffer __fastcall(L, buf, size, name), ret 8.
//   scripts      0x702710 cdecl(object, script ref, fmt, va_list *): runs one
//                frame script (events, OnLoad, OnShow...); outermost only and
//                not inside a .lua file (that is the file's own time).
//
// Self time = total minus the addon loads it started. An addon's "other" time
// (self minus its .lua files and scripts) is mostly its XML: parsing, frames.
// Scripts outside any addon load go to "(events after loading)" (PLAYER_LOGIN...).
#pragma once

#include <stdint.h>
#include <string.h>

namespace loadtime {

constexpr int NAME_MAX = 64;
constexpr int SLOTS = 512;  // addons (and other keys) tallied
constexpr int DEPTH = 16;   // nested addon loads (dependencies)
constexpr int TOP_FILES = 12;
constexpr int PATH_MAX_ = 128;

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c == '/' ? '\\' : c; }

inline bool startsWithI(const char *s, const char *prefix) {
    for (; *prefix; s++, prefix++)
        if (lower(*s) != lower(*prefix)) return false;
    return true;
}

inline bool containsI(const char *s, const char *needle) {
    for (; *s; s++)
        if (startsWithI(s, needle)) return true;
    return false;
}

// What a file outside any addon load belongs to: "FrameXML", "GlueXML",
// "addon <Name>" (a file of Interface\AddOns\<Name>\ read by itself) or "other".
inline void keyOfPath(const char *path, char *out) {
    if (*path == '@') path++;
    if (startsWithI(path, "Interface\\AddOns\\")) {
        const char *p = path + 17;
        int n = 0;
        while (p[n] && p[n] != '\\' && p[n] != '/' && n < NAME_MAX - 1) n++;
        memcpy(out, p, (size_t)n);
        out[n] = 0;
        return;
    }
    const char *k = startsWithI(path, "Interface\\FrameXML\\") ? "(FrameXML)"
                    : startsWithI(path, "Interface\\GlueXML\\") ? "(GlueXML)"
                                                                 : "(other files)";
    strcpy(out, k);
}

inline bool isSavedVariables(const char *path) { return containsI(path, "\\SavedVariables\\"); }

struct Entry {
    char name[NAME_MAX];
    uint32_t loads, files;
    int64_t self, lua, compile, sv, scripts; // ticks: own time, .lua files, compiling, SavedVariables files, scripts run
    int64_t toc, exists; // 0.9.51: in its TOC file loader (0x6EDB90), in file-exists checks (0x648A30)
    int64_t own;         // 0.9.54: its own scripts (by the owner word of the script), wherever they ran
};

struct SlowFile {
    char path[PATH_MAX_];
    int64_t ticks, compile;
};

struct Frame {
    int entry;   // index into e, -1 when the table was full
    int64_t start, child;
};

struct Tally {
    Entry *e; // SLOTS entries, zeroed
    uint32_t used, dropped;
    Frame stack[DEPTH];
    int depth;
    int64_t addons;   // outermost addon loads, in all
    int64_t outside;  // .lua files outside addon loads (FrameXML...)
    int64_t compile;  // all compiling inside files
    int64_t scripts;  // all scripts run (outside files)
    int64_t firstAddon, lastAddonEnd; // 0.9.54: phases (time stamps, valid when anyAddon)
    bool anyAddon;
    SlowFile slow[TOP_FILES];
    int nslow;

    int find(const char *name) {
        for (uint32_t i = 0; i < used; i++)
            if (strcmp(e[i].name, name) == 0) return (int)i;
        if (used >= (uint32_t)SLOTS) {
            dropped++;
            return -1;
        }
        size_t n = strlen(name);
        if (n >= (size_t)NAME_MAX) n = NAME_MAX - 1;
        memcpy(e[used].name, name, n);
        e[used].name[n] = 0;
        return (int)used++;
    }

    // Addon load start / end (end gets the time stamp at return).
    void addonBegin(const char *name, int64_t t) {
        if (depth == 0 && !anyAddon) firstAddon = t, anyAddon = true;
        if (depth >= DEPTH) {
            depth++;
            return;
        }
        Frame &f = stack[depth++];
        f.entry = find(name);
        f.start = t;
        f.child = 0;
        if (f.entry >= 0) e[f.entry].loads++;
    }
    void addonEnd(int64_t t) {
        if (depth <= 0) return;
        if (--depth >= DEPTH) return;
        Frame &f = stack[depth];
        int64_t total = t - f.start;
        if (f.entry >= 0) e[f.entry].self += total - f.child;
        if (depth > 0) {
            if (depth - 1 < DEPTH) stack[depth - 1].child += total;
        } else {
            addons += total;
            lastAddonEnd = t;
        }
    }
    int current() const { return depth > 0 && depth <= DEPTH ? stack[depth - 1].entry : -2; }

    // One .lua file and the compiling inside it.
    void file(const char *path, int64_t ticks, int64_t comp) {
        compile += comp;
        int i = current();
        if (i == -2) { // not inside an addon load
            char k[NAME_MAX];
            keyOfPath(path, k);
            i = find(k);
            outside += ticks;
            if (i >= 0) e[i].self += ticks;
        }
        if (i >= 0) {
            Entry &x = e[i];
            x.files++;
            x.lua += ticks;
            x.compile += comp;
            if (isSavedVariables(path)) x.sv += ticks;
        }
        keepSlow(path, ticks, comp);
    }
    // Time in the TOC loader / in file-exists checks, for the addon being loaded (else ignored).
    void toc(int64_t ticks) {
        int i = current();
        if (i >= 0) e[i].toc += ticks;
    }
    void exists(int64_t ticks) {
        int i = current();
        if (i >= 0) e[i].exists += ticks;
    }
    // One frame script run (events, OnLoad...): to the addon being loaded, or after loading.
    void script(int64_t ticks) {
        scripts += ticks;
        int i = current();
        if (i == -2) {
            i = find(anyAddon ? "(events after loading)" : "(scripts before the addons)");
            if (i >= 0) e[i].self += ticks;
        }
        if (i >= 0) e[i].scripts += ticks;
    }
    // A script's time to the addon that owns its code (null owner: the Blizzard UI).
    void ownScript(const char *owner, int64_t ticks) {
        int i = find(owner && *owner ? owner : "(Blizzard UI scripts)");
        if (i >= 0) e[i].own += ticks;
    }
    void keepSlow(const char *path, int64_t ticks, int64_t comp) {
        int j = nslow < TOP_FILES ? nslow++ : TOP_FILES;
        if (j == TOP_FILES) {
            if (ticks <= slow[TOP_FILES - 1].ticks) return;
            j = TOP_FILES - 1;
        }
        while (j > 0 && slow[j - 1].ticks < ticks) {
            slow[j] = slow[j - 1];
            j--;
        }
        if (*path == '@') path++;
        size_t n = strlen(path);
        if (n >= (size_t)PATH_MAX_) path += n - (PATH_MAX_ - 1), n = PATH_MAX_ - 1; // keep the end
        memcpy(slow[j].path, path, n);
        slow[j].path[n] = 0;
        slow[j].ticks = ticks;
        slow[j].compile = comp;
    }

    // Entries by the larger of own time and own scripts, most first.
    static int64_t weight(const Entry &x) { return x.self > x.own ? x.self : x.own; }
    int top(int *out, int n) const {
        int k = 0;
        for (uint32_t i = 0; i < used; i++) {
            int j = k < n ? k++ : n;
            if (j == n) {
                if (weight(e[i]) <= weight(e[out[n - 1]])) continue;
                j = n - 1;
            }
            while (j > 0 && weight(e[out[j - 1]]) < weight(e[i])) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = (int)i;
        }
        return k;
    }

    void clear() {
        memset(e, 0, sizeof(Entry) * SLOTS);
        used = dropped = 0;
        depth = 0;
        addons = outside = compile = scripts = 0;
        firstAddon = lastAddonEnd = 0;
        anyAddon = false;
        nslow = 0;
    }
};

// 0.9.55: script handlers by function ("<file>:<line where it is defined>").
struct Handlers {
    static constexpr int N = 512, KEY = 112;
    struct H {
        char key[KEY];
        uint32_t calls;
        int64_t ticks;
    } h[N];
    int used;
    uint32_t dropped;
    void clear() { used = 0, dropped = 0; }
    // file: a chunk name ("@Interface\AddOns\x\y.lua"); the AddOns prefix is dropped.
    void add(const char *file, int line, int64_t ticks) {
        char k[KEY];
        if (*file == '@') file++;
        if (startsWithI(file, "Interface\\AddOns\\")) file += 17;
        size_t n = strlen(file);
        if (n > (size_t)KEY - 16) file += n - (KEY - 16), n = KEY - 16; // keep the end
        memcpy(k, file, n);
        int m = (int)n;
        k[m++] = ':';
        char num[12];
        int d = 0;
        unsigned v = line < 0 ? 0u : (unsigned)line;
        do num[d++] = (char)('0' + v % 10), v /= 10; while (v && d < 11);
        while (d) k[m++] = num[--d];
        k[m] = 0;
        for (int i = 0; i < used; i++)
            if (strcmp(h[i].key, k) == 0) {
                h[i].calls++;
                h[i].ticks += ticks;
                return;
            }
        if (used >= N) {
            dropped++;
            return;
        }
        memcpy(h[used].key, k, (size_t)m + 1);
        h[used].calls = 1;
        h[used].ticks = ticks;
        used++;
    }
    int top(int *out, int n) const {
        int k = 0;
        for (int i = 0; i < used; i++) {
            int j = k < n ? k++ : n;
            if (j == n) {
                if (h[i].ticks <= h[out[n - 1]].ticks) continue;
                j = n - 1;
            }
            while (j > 0 && h[out[j - 1]].ticks < h[i].ticks) {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = i;
        }
        return k;
    }
};

} // namespace loadtime
