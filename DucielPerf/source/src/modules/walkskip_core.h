// Which folders the client's loose-file walk may skip (pure logic; tested by
// tests/test_walkskip.cpp). Used by perf_walkskip.cpp.
//
// At the login screen and again at every UI load the client indexes every
// file under its folder (0x646EA0 -> 0x646910, recursive): a stat per entry,
// ~22,000 entries and ~420 ms on one install (docs/freeze-triage.md). The
// index only serves the game's own loose-file reads (Interface\..., Data\...,
// WTF\...), so folders those paths never go through can be left out:
//
//   - any folder whose name starts with '.' (.git inside addons, .claude,
//     .tmp.driveupload): no game path contains one;
//   - in the game folder itself: folders starting with '_' (_backup...) and
//     Screenshots, Logs, Errors, Documentation (the game writes them, never
//     reads them through the index).
//
// rel: the folder's path relative to the walk's root, '\' or '/' separated,
// no trailing separator ("Interface\AddOns\pfUI\.git"). gameRoot: the walk's
// root is the game folder (its other roots are not skipped by name).
#pragma once

namespace walkskip {

inline char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

inline bool equalsI(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (lower(*a) != lower(*b)) return false;
    return !*a && !*b;
}

inline bool skipFolder(const char *rel, bool gameRoot) {
    if (!rel || !*rel) return false;
    const char *name = rel;
    bool top = true;
    for (const char *p = rel; *p; p++)
        if ((*p == '\\' || *p == '/') && p[1]) name = p + 1, top = false;
    // A trailing separator ("Logs\") belongs to the name, not a deeper level.
    char buf[64];
    int n = 0;
    for (const char *p = name; *p && *p != '\\' && *p != '/' && n < 63; p++) buf[n++] = *p;
    buf[n] = 0;
    if (!n) return false;
    if (buf[0] == '.') return buf[1] != 0 && !(buf[1] == '.' && !buf[2]); // not "." or ".."
    if (!top || !gameRoot) return false;
    if (buf[0] == '_') return true;
    static const char *const k_names[] = {"Screenshots", "Logs", "Errors", "Documentation"};
    for (const char *k : k_names)
        if (equalsI(buf, k)) return true;
    return false;
}

} // namespace walkskip
