// Replay sandbox (1.0): which paths a replay must not write, and where they go instead.
// Pure functions (no game, no hooks), tested in tests/test_replaysandbox.cpp; the
// file API detours are in replaysandbox.cpp, the design in docs/netreplay.md.
//
// Redirected (relative to the WoW folder; ASCII case and / vs \ ignored):
//   CustomData\...          nampower's WriteCustomFile / ReadCustomFile / CustomFileExists
//                           (ChronicleCompanion, PerfLog, MessageBox...)
//   Imports\...             ExportFile / ImportFile (SuperWoW, nampower)
//   Logs\WoWCombatLog.txt   the game's combat log (LoggingCombat)
//   Logs\WoWChatLog.txt     the game's chat log (LoggingChat)
// to <WoW>\Replays\Sandbox\<the same relative path>. Nothing else: WTF (SavedVariables
// are already never saved from a replay), Logs\ducielperf*.log, Replays\, Screenshots\.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace rsandbox {

enum Area { NONE = 0, CUSTOMDATA, IMPORTS, LOGFILE };

inline wchar_t foldW(wchar_t c) {
    if (c >= L'A' && c <= L'Z') return (wchar_t)(c + 32);
    if (c == L'/') return L'\\';
    return c;
}

// p starts with prefix (folded compare); returns the rest, or nullptr.
inline const wchar_t *afterPrefix(const wchar_t *p, const wchar_t *prefix) {
    for (; *prefix; p++, prefix++)
        if (foldW(*p) != foldW(*prefix)) return nullptr;
    return p;
}

inline bool equalsFolded(const wchar_t *a, const wchar_t *b) {
    const wchar_t *r = afterPrefix(a, b);
    return r && *r == 0;
}

// "\\?\D:\..." -> "D:\..." (the long-path form names the same file); "\\?\UNC\..." is not a
// local game path and stays as is.
inline const wchar_t *stripLongPrefix(const wchar_t *p) {
    if (p[0] == L'\\' && p[1] == L'\\' && (p[2] == L'?' || p[2] == L'.') && p[3] == L'\\' && p[4] && p[5] == L':')
        return p + 4;
    return p;
}

// Which redirected part of the game folder a full path (GetFullPathNameW's) is in.
// game: the WoW folder with its trailing backslash. *rel: the path after it.
inline Area classify(const wchar_t *full, const wchar_t *game, const wchar_t **rel) {
    if (!full || !game || !game[0]) return NONE;
    const wchar_t *r = afterPrefix(stripLongPrefix(full), game);
    if (!r) return NONE;
    Area a = NONE;
    const wchar_t *rest;
    if ((rest = afterPrefix(r, L"CustomData")) && (*rest == 0 || foldW(*rest) == L'\\')) a = CUSTOMDATA;
    else if ((rest = afterPrefix(r, L"Imports")) && (*rest == 0 || foldW(*rest) == L'\\')) a = IMPORTS;
    else if (equalsFolded(r, L"Logs\\WoWCombatLog.txt") || equalsFolded(r, L"Logs\\WoWChatLog.txt")) a = LOGFILE;
    if (a != NONE && rel) *rel = r;
    return a;
}

// out = root + rel (root ends with a backslash). False when it does not fit.
inline bool join(wchar_t *out, size_t cap, const wchar_t *root, const wchar_t *rel) {
    size_t n = 0;
    for (const wchar_t *s = root; *s; s++) {
        if (n + 1 >= cap) return false;
        out[n++] = *s;
    }
    for (const wchar_t *s = rel; *s; s++) {
        if (n + 1 >= cap) return false;
        out[n++] = *s == L'/' ? L'\\' : *s;
    }
    out[n] = 0;
    return true;
}

// CreateFile access and disposition that can change or create the file (write, append,
// delete, attributes, security): those go to the sandbox. Read-only opens of a file the
// sandbox does not have read the real one (the addon sees its own config, nothing is copied).
constexpr uint32_t K_GENERIC_WRITE = 0x40000000, K_GENERIC_ALL = 0x10000000, K_FILE_WRITE_DATA = 0x0002,
                   K_FILE_APPEND_DATA = 0x0004, K_FILE_WRITE_EA = 0x0010, K_FILE_WRITE_ATTRIBUTES = 0x0100,
                   K_DELETE = 0x00010000, K_WRITE_DAC = 0x00040000, K_WRITE_OWNER = 0x00080000,
                   K_MAXIMUM_ALLOWED = 0x02000000;
constexpr uint32_t K_CREATE_NEW = 1, K_CREATE_ALWAYS = 2, K_OPEN_EXISTING = 3, K_OPEN_ALWAYS = 4,
                   K_TRUNCATE_EXISTING = 5;

inline bool writeIntent(uint32_t access, uint32_t disposition) {
    if (disposition != K_OPEN_EXISTING) return true; // creates or truncates
    return (access & (K_GENERIC_WRITE | K_GENERIC_ALL | K_FILE_WRITE_DATA | K_FILE_APPEND_DATA | K_FILE_WRITE_EA |
                      K_FILE_WRITE_ATTRIBUTES | K_DELETE | K_WRITE_DAC | K_WRITE_OWNER | K_MAXIMUM_ALLOWED)) != 0;
}

// A write open of a file the sandbox does not have yet, while the real one exists:
//   OPEN_EXISTING (read-write, "r+")  -> copy the real file first (the program reads it back)
//   TRUNCATE_EXISTING                 -> CREATE_ALWAYS (empty anyway)
//   others (append "a", "w", OPEN_ALWAYS, CREATE_*) -> a new file in the sandbox, nothing
//                                        copied: an append writes only what is appended
enum Prep { PREP_NONE, PREP_COPY, PREP_CREATE };
inline Prep prepareWrite(uint32_t disposition, bool in_sandbox, bool in_real) {
    if (in_sandbox || !in_real) return PREP_NONE;
    if (disposition == K_OPEN_EXISTING) return PREP_COPY;
    if (disposition == K_TRUNCATE_EXISTING) return PREP_CREATE;
    return PREP_NONE;
}

// FNV-1a of the folded path: the files already reported in ducielperf.log.
inline uint32_t pathHash(const wchar_t *p) {
    uint32_t h = 2166136261u;
    for (; *p; p++) h = (h ^ (uint32_t)foldW(*p)) * 16777619u;
    return h;
}

} // namespace rsandbox
