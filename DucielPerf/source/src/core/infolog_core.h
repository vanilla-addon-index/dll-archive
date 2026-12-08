// Session info log rules (0.9.26), shared by infolog.cpp and tests/test_infolog.cpp.
// What may be written about the player, and how Config.wtf lines are read.
#pragma once

#include <ctype.h>
#include <stddef.h>
#include <string.h>

namespace infolog {

// Case-insensitive "starts with".
inline bool startsWithI(const char *s, const char *prefix) {
    for (; *prefix; s++, prefix++)
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return false;
    return true;
}

// May this Config.wtf CVar be written? The account name (half of the login)
// and anything that looks like a password or a session never; the realm and
// the last character only with info_names.
inline bool cvarAllowed(const char *key, bool names) {
    if (startsWithI(key, "account") || startsWithI(key, "password") || startsWithI(key, "session") ||
        startsWithI(key, "token") || startsWithI(key, "savedAccount"))
        return false;
    if (!names && (startsWithI(key, "realm") || startsWithI(key, "lastCharacter") || startsWithI(key, "lastAccount")))
        return false;
    return true;
}

// One Config.wtf line: `SET key "value"`. Copies key and value (truncated
// to their buffers); false for anything else.
inline bool parseCvarLine(const char *line, char *key, size_t klen, char *value, size_t vlen) {
    while (*line == ' ' || *line == '\t') line++;
    if (!startsWithI(line, "SET ")) return false;
    line += 4;
    while (*line == ' ') line++;
    size_t k = 0;
    while (*line && *line != ' ' && *line != '\t') {
        if (k + 1 < klen) key[k++] = *line;
        line++;
    }
    key[k] = 0;
    if (!k) return false;
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '"') line++;
    size_t v = 0;
    while (*line && *line != '"' && *line != '\r' && *line != '\n') {
        if (v + 1 < vlen) value[v++] = *line;
        line++;
    }
    value[v] = 0;
    return true;
}

// A module path outside the WoW folder is written as its file name only (a
// full path can contain the Windows user name).
inline const char *shownPath(const char *path, const char *wowDir) {
    size_t n = strlen(wowDir);
    if (n && startsWithI(path, wowDir)) return path + n;
    const char *slash = strrchr(path, '\\');
    return slash ? slash + 1 : path;
}

} // namespace infolog
