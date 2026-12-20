// Addon folder names (setting addoncase, 1.2): the rules, shared by the DLL
// (addoncase.cpp) and the test (tests/test_addoncase.cpp).
// Why and how: docs/addon-folder-case.md.
//
// The client names an addon after its folder, as written on disk, and finds
// the .toc whatever its case. An addon compares that name exactly
// (`if arg1 == "pfQuest"` on ADDON_LOADED), so pfQuest in a folder "pfquest"
// loads but never starts. For a top-level folder whose .toc is written with
// another case, check() picks the name to give the client:
//   1. no .toc, two .toc or two folders that differ only by case: the
//      folder's name, as always;
//   2. the addon's own Lua / XML compares something with the .toc's spelling
//      (== or ~= beside the quoted name): the .toc's; only with the folder's:
//      the folder's;
//   3. a .toc all in lower case says nothing about the name: the folder's;
//   4. only the folder's spelling is quoted or used in a path: the folder's;
//   5. else the .toc's.
// Files are read only for those folders. Case is ASCII case, as in the
// client's own name lookups (0x64B3F0, 0x64A4C0).
#pragma once

#include <stddef.h>
#include <string.h>

#include <string>
#include <vector>

#include "nestedaddons_core.h" // equalsNoCase, lower, isSep, tocName

namespace addoncase {

constexpr size_t MAX_READ = 64u << 20; // bytes of Lua / XML read per addon, at most
constexpr int MAX_LISTINGS = 500;      // folders listed inside one addon, at most

enum Verdict {
    RENAME,      // the .toc's spelling
    TWO_FOLDERS, // another folder has the same name but for case
    TWO_TOCS,    // two .toc files fit, neither has the folder's spelling
    CODE,        // the addon's code uses the folder's spelling
    LOWER_TOC,   // the .toc is all in lower case, and no code compares with it
};

inline const char *verdictText(Verdict v) {
    switch (v) {
    case RENAME: return "corrected";
    case TWO_FOLDERS: return "two folders with this name";
    case TWO_TOCS: return "two .toc files with this name";
    case CODE: return "the addon's code uses the folder's spelling";
    default: return "the .toc is all in lower case";
    }
}

// A folder whose .toc is spelled differently.
struct Entry {
    std::string folder; // as written on disk
    std::string name;   // the .toc's spelling, same length
    Verdict verdict = RENAME;
    size_t bytesRead = 0; // of Lua / XML
};

// Which spelling an addon's files use, for the two we choose between.
struct Evidence {
    bool compared[2] = {false, false}; // [0] the .toc's, [1] the folder's
    bool written[2] = {false, false};  // quoted, or a folder in a path
};

inline bool isQuote(char c) { return c == '"' || c == '\''; }
inline bool isCompare(char a, char b) { return b == '=' && (a == '=' || a == '~'); }
inline bool isBlank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Looks for toc and folder (same name but for case) in one file.
inline void look(const char *p, size_t n, const std::string &toc, const std::string &folder, Evidence &e) {
    const size_t len = toc.size();
    if (len == 0 || n < len + 2) return;
    const char first = nested::lower(toc[0]);
    for (size_t i = 1; i + len < n; i++) { // a character before and after
        if (nested::lower(p[i]) != first) continue;
        const char before = p[i - 1], after = p[i + len];
        const bool quoted = isQuote(before) && after == before;
        const bool path = (nested::isSep(before) || isQuote(before)) && (nested::isSep(after) || isQuote(after));
        if (!quoted && !path) continue;
        int which;
        if (!memcmp(p + i, toc.data(), len)) which = 0;
        else if (!memcmp(p + i, folder.data(), len)) which = 1;
        else continue;
        e.written[which] = true;
        if (quoted) {
            size_t b = i - 1; // the opening quote
            while (b > 0 && isBlank(p[b - 1])) b--;
            size_t a = i + len + 1; // after the closing quote
            while (a < n && isBlank(p[a])) a++;
            if ((b >= 2 && isCompare(p[b - 2], p[b - 1])) || (a + 1 < n && isCompare(p[a], p[a + 1])))
                e.compared[which] = true;
        }
        i += len;
    }
}

inline bool allLower(const std::string &s) {
    for (char c : s)
        if (c >= 'A' && c <= 'Z') return false;
    return true;
}

inline Verdict decide(const Evidence &e, const std::string &toc) {
    if (e.compared[0]) return RENAME;
    if (e.compared[1]) return CODE;
    if (allLower(toc)) return LOWER_TOC;
    if (!e.written[0] && e.written[1]) return CODE;
    return RENAME;
}

inline bool isCodeFile(const std::string &f) {
    size_t n = f.size();
    return n > 4 && (nested::equalsNoCase(f.c_str() + n - 4, ".lua") || nested::equalsNoCase(f.c_str() + n - 4, ".xml"));
}

// Reads the addon's Lua and XML, its own folder first, until one comparison
// with the .toc's spelling is found (nothing can change the verdict then).
template <typename List, typename Read>
inline Evidence readAddon(List &list, Read &read, const std::string &folder, const std::string &toc, size_t &bytes) {
    Evidence e;
    size_t total = 0;
    int listings = 0;
    std::vector<std::string> todo(1, folder);
    for (size_t k = 0; k < todo.size() && listings < MAX_LISTINGS; k++) {
        const std::string dir = todo[k];
        std::vector<std::string> dirs, files;
        listings++;
        if (!list(dir, dirs, files)) continue;
        for (const std::string &f : files) {
            if (!isCodeFile(f)) continue;
            if (total >= MAX_READ) break;
            std::string data;
            if (!read(dir + "\\" + f, MAX_READ - total, data)) continue;
            total += data.size();
            look(data.data(), data.size(), toc, folder, e);
            if (e.compared[0]) break;
        }
        if (e.compared[0] || total >= MAX_READ) break;
        for (const std::string &d : dirs) todo.push_back(dir + "\\" + d);
    }
    bytes = total;
    return e;
}

// Looks at one top-level folder: false (e untouched) when there is nothing to
// decide, so the folder's name is right or the client will not list it.
//   list(path, dirs, files): the subfolder names and file names of
//                            Interface\AddOns\ + path ("" = AddOns itself)
//   read(path, max, data):   a file's first max bytes
template <typename List, typename Read>
inline bool check(List list, Read read, const std::string &folder, Entry &e) {
    std::vector<std::string> dirs, files;
    if (folder.empty() || !list(folder, dirs, files)) return false;
    std::string toc;
    int others = 0;
    for (const std::string &f : files) {
        std::string name = nested::tocName(f);
        if (name == folder) return false;
        if (!name.empty() && nested::equalsNoCase(name.c_str(), folder.c_str())) toc = name, others++;
    }
    if (others == 0) return false;
    e.folder = folder, e.name = toc;
    std::vector<std::string> top, topFiles;
    int same = 0;
    if (list(std::string(), top, topFiles))
        for (const std::string &t : top) same += nested::equalsNoCase(t.c_str(), folder.c_str());
    if (same != 1) e.verdict = TWO_FOLDERS;
    else if (others > 1) e.verdict = TWO_TOCS;
    else e.verdict = decide(readAddon(list, read, folder, toc, e.bytesRead), toc);
    return true;
}

} // namespace addoncase
