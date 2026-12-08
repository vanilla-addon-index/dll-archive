// Checks the Lua pattern prefilter (src/modules/pattern_prefilter.h) against
// the real Lua 5.0.3 string library.
//
// Invariant: if Lua finds a match (string.find returns a position,
// string.gsub replaces something, string.gfind yields something), the
// prefilter must not have rejected that subject/pattern pair.
//
//   test_prefilter [fuzz_iterations] [patterns.txt subjects.txt]
// patterns.txt / subjects.txt: one entry per line (real-world corpus).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "../src/modules/pattern_prefilter.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

static lua_State *L;
static long g_checked, g_matched, g_rejected, g_violations, g_errors;

// Runs fn(subject, pattern) in Lua; returns 1 if it matched, 0 if not, -1 on error.
static int luaMatches(const char *fn, const std::string &s, const std::string &p) {
    lua_getglobal(L, "check");
    lua_pushstring(L, fn);
    lua_pushlstring(L, s.data(), s.size());
    lua_pushlstring(L, p.data(), p.size());
    if (lua_pcall(L, 3, 1, 0) != 0) {
        lua_pop(L, 1);
        return -1;
    }
    int r = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return r;
}

static void check(const std::string &s, const std::string &p, bool verbose_fail) {
    static const char *const fns[] = {"find", "gsub", "gfind"};
    for (const char *fn : fns) {
        // Same rule as perf_strings.cpp: only gfind treats a leading '^' as a literal.
        bool anchored = strcmp(fn, "gfind") != 0;
        bool rejects = prefilter::prefilterRejects(s.data(), s.size(), p.data(), p.size(), anchored);
        int m = luaMatches(fn, s, p);
        if (m < 0) {
            g_errors++;
            return; // malformed pattern: Lua raises an error, nothing to compare
        }
        g_checked++;
        if (m) g_matched++;
        if (rejects) g_rejected++;
        if (m && rejects) {
            g_violations++;
            if (verbose_fail && g_violations <= 20)
                printf("VIOLATION %s: subject=[%s] pattern=[%s]\n", fn, s.c_str(), p.c_str());
        }
    }
}

// --- Random generation -------------------------------------------------------------

static unsigned long long g_rng = 0x2545F4914F6CDD1Dull;
static unsigned rnd(unsigned n) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (unsigned)(g_rng % n);
}

static std::string randomPattern() {
    static const char *const tokens[] = {
        "a", "b", "ab", "ba", "abab", "aab", "abba", "babab", " ", "1", "x", ".", "%a", "%d", "%s",
        "%w", "%l", "%u", "%p", "%%", "%.", "%-", "%+", "[ab]", "[^a]", "[a-b]", "[%d]", "[]a]", "(",
        ")", "()", "%1", "-", "+", "*", "?", "$", "^", "%z",
    };
    static const char *const quants[] = {"", "", "", "+", "*", "-", "?"};
    std::string p;
    if (rnd(5) == 0) p += "^";
    unsigned n = 1 + rnd(7);
    for (unsigned i = 0; i < n; i++) {
        p += tokens[rnd(sizeof tokens / sizeof *tokens)];
        p += quants[rnd(sizeof quants / sizeof *quants)];
    }
    if (rnd(6) == 0) p += "$";
    return p;
}

static std::string randomSubject() {
    static const char alphabet[] = "aabbab1 x.%-+()[]^$?*AB\t";
    std::string s;
    unsigned n = rnd(24);
    for (unsigned i = 0; i < n; i++) s += alphabet[rnd(sizeof alphabet - 1)];
    if (rnd(3) == 0) { // splice in a pattern-like literal so long runs sometimes match
        static const char *const words[] = {"abab", "abba", "babab", "aab", "ab ab"};
        s.insert(rnd((unsigned)s.size() + 1), words[rnd(5)]);
    }
    return s;
}

static std::vector<std::string> readLines(const char *path) {
    std::vector<std::string> out;
    FILE *f = fopen(path, "rb");
    if (!f) return out;
    char buf[4096];
    while (fgets(buf, sizeof buf, f)) {
        size_t n = strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
        if (n) out.emplace_back(buf, n);
    }
    fclose(f);
    return out;
}

static void report(const char *label) {
    printf("%-10s checked=%ld matched=%ld prefilter_skipped=%ld malformed=%ld VIOLATIONS=%ld\n", label, g_checked,
           g_matched, g_rejected, g_errors, g_violations);
}

int main(int argc, char **argv) {
    L = lua_open();
    luaopen_base(L);
    luaopen_string(L);
    lua_settop(L, 0);
    static const char check_src[] =
        "function check(fn, s, p)\n"
        "  if fn == 'find' then return string.find(s, p) ~= nil end\n"
        "  if fn == 'gsub' then local _, n = string.gsub(s, p, '%0'); return n > 0 end\n"
        "  for _ in string.gfind(s, p) do return true end\n"
        "  return false\n"
        "end\n";
    if (luaL_loadbuffer(L, check_src, strlen(check_src), "check") || lua_pcall(L, 0, 0, 0)) {
        printf("lua setup failed: %s\n", lua_tostring(L, -1));
        return 2;
    }

    long iterations = argc > 1 ? atol(argv[1]) : 200000;
    for (long i = 0; i < iterations; i++) check(randomSubject(), randomPattern(), true);
    report("fuzz");
    long fuzz_violations = g_violations;

    if (argc > 3) {
        std::vector<std::string> pats = readLines(argv[2]), subs = readLines(argv[3]);
        g_checked = g_matched = g_rejected = g_errors = g_violations = 0;
        for (const std::string &p : pats)
            for (const std::string &s : subs) check(s, p, true);
        printf("corpus     %zu patterns x %zu subjects\n", pats.size(), subs.size());
        report("corpus");
    }
    bool ok = fuzz_violations == 0 && g_violations == 0;
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
