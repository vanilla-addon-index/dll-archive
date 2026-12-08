// Nested addons (setting nestedaddons, 0.9.28): the rules, shared by the DLL
// (nestedaddons.cpp) and the test (tests/test_nestedaddons.cpp).
// Why and how: docs/nested-addons.md.
//
// The client lists only the folders directly under Interface\AddOns, and an
// addon entry keeps only its name: every path is rebuilt as
// Interface\AddOns\<name>\... (the .toc, then each file the .toc lists,
// relative to it). So a pack nested in its parent addon
// (Interface\AddOns\BigWigs\Raids\MC\BigWigs_MC.toc) is
//   1. found here: a file <A>_<X>.toc in a folder one or two levels inside a
//      top-level addon <A>; the pack's name is the .toc name;
//   2. registered with the client's own function under its name;
//   3. reached through a path rewrite: Interface\AddOns\BigWigs_MC\x.lua ->
//      Interface\AddOns\BigWigs\Raids\MC\x.lua.
// A real top-level folder of the same name (a junction or a copy) wins: that
// pack is not added.
#pragma once

#include <stddef.h>
#include <string.h>

#include <string>
#include <vector>

namespace nested {

constexpr const char *ROOT = "Interface\\AddOns\\";
constexpr size_t ROOT_LEN = 17;
constexpr int MAX_PACKS = 256;
constexpr size_t NAME_MAX = 64;  // with the NUL
constexpr size_t REL_MAX = 192;  // folder under ROOT, with the NUL
constexpr int MAX_LISTINGS = 4000; // folder listings per scan, at most

struct Pack {
    char name[NAME_MAX]; // BigWigs_MC
    char rel[REL_MAX];   // BigWigs\Raids\MC (under ROOT)
};

// Built once per scan, then only read (the file functions read it from any
// thread): a new map replaces the old one, which is never freed.
struct Map {
    int n = 0;
    Pack p[MAX_PACKS];
};

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }
inline bool isSep(char c) { return c == '\\' || c == '/'; }

inline bool equalsNoCase(const char *a, const char *b) {
    for (;; a++, b++) {
        if (lower(*a) != lower(*b)) return false;
        if (!*a) return true;
    }
}

// a starts with b (b's length), case-insensitive; '/' matches '\'.
inline bool prefixNoCase(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (!x) return false;
        if (isSep(x) && isSep(y)) continue;
        if (lower(x) != lower(y)) return false;
    }
    return true;
}

// <name> belongs to <parent>: "<parent>_" followed by at least one character.
inline bool isPackOf(const char *parent, const char *name) {
    size_t n = strlen(parent);
    return n > 0 && prefixNoCase(name, parent, n) && name[n] == '_' && name[n + 1] != 0;
}

// The .toc name without ".toc" if it is one, else "".
inline std::string tocName(const std::string &file) {
    size_t n = file.size();
    if (n <= 4 || !equalsNoCase(file.c_str() + n - 4, ".toc")) return std::string();
    return file.substr(0, n - 4);
}

// Packs found under ROOT. A pack of top-level addon <A> is a file <A>_<X>.toc
// in a folder one or two levels inside <A> (<A>\Raids\MC\<A>_MC.toc,
// <A>\<A>_X\<A>_X.toc); its name is the .toc name. Skipped: names of
// top-level folders (a junction or a copy is there), names already found,
// the folders inside a pack's own folder.
//   list(path, dirs, files): the subfolder names (without "." and "..") and
//                            file names of ROOT + path ("" = ROOT itself);
//                            false if it cannot be listed
template <typename List>
inline Map *discover(List list, int *listings = nullptr) {
    Map *m = new Map();
    int lists = 0;
    std::vector<std::string> top, topFiles;
    lists++;
    if (!list(std::string(), top, topFiles)) {
        if (listings) *listings = lists;
        return m;
    }
    auto taken = [&](const std::string &name) {
        for (const std::string &t : top)
            if (equalsNoCase(t.c_str(), name.c_str())) return true;
        for (int i = 0; i < m->n; i++)
            if (equalsNoCase(m->p[i].name, name.c_str())) return true;
        return false;
    };
    // The packs in folder `rel` of addon `a`; true if there was one.
    auto packsIn = [&](const std::string &a, const std::string &rel, const std::vector<std::string> &files) {
        bool any = false;
        for (const std::string &f : files) {
            std::string name = tocName(f);
            if (name.empty() || !isPackOf(a.c_str(), name.c_str())) continue;
            any = true;
            if (m->n >= MAX_PACKS || name.size() >= NAME_MAX || rel.size() >= REL_MAX || taken(name)) continue;
            Pack &p = m->p[m->n++];
            memcpy(p.name, name.c_str(), name.size() + 1);
            memcpy(p.rel, rel.c_str(), rel.size() + 1);
        }
        return any;
    };
    for (const std::string &a : top) {
        std::vector<std::string> d1, f1;
        if (lists >= MAX_LISTINGS) break;
        lists++;
        if (!list(a, d1, f1)) continue;
        for (const std::string &s : d1) {
            std::string p1 = a + "\\" + s;
            std::vector<std::string> d2, f2;
            if (lists >= MAX_LISTINGS) break;
            lists++;
            if (!list(p1, d2, f2) || packsIn(a, p1, f2)) continue; // <A>\<X>\<A>_X.toc
            for (const std::string &s2 : d2) {
                std::string p2 = p1 + "\\" + s2;
                std::vector<std::string> d3, f3;
                if (lists >= MAX_LISTINGS) break;
                lists++;
                if (list(p2, d3, f3)) packsIn(a, p2, f3); // <A>\<sub>\<X>\<A>_X.toc
            }
        }
    }
    if (listings) *listings = lists;
    return m;
}

// Interface\AddOns\<pack>\rest -> Interface\AddOns\<rel>\rest in out (cap bytes).
// Also Interface\AddOns\<pack> alone. Case-insensitive, '/' or '\'. Returns
// false (out untouched) when the path is not inside a pack or does not fit.
inline bool rewrite(const Map *m, const char *path, char *out, size_t cap) {
    if (!m || m->n == 0 || !path || !prefixNoCase(path, ROOT, ROOT_LEN)) return false;
    const char *rest = path + ROOT_LEN;
    for (int i = 0; i < m->n; i++) {
        const Pack &p = m->p[i];
        size_t n = strlen(p.name);
        if (!prefixNoCase(rest, p.name, n) || (rest[n] && !isSep(rest[n]))) continue;
        size_t rl = strlen(p.rel), tail = strlen(rest + n);
        if (ROOT_LEN + rl + tail + 1 > cap) return false;
        memcpy(out, ROOT, ROOT_LEN);
        memcpy(out + ROOT_LEN, p.rel, rl);
        memcpy(out + ROOT_LEN + rl, rest + n, tail + 1);
        return true;
    }
    return false;
}

} // namespace nested
