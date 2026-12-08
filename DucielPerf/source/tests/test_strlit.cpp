// Checks the plain-text gsub / gfind (src/modules/strlit_core.h) against the
// real Lua 5.0.3 string library: for every subject / plain pattern /
// replacement, the same result string, replacement count and gfind matches.
//
//   test_strlit [fuzz_iterations]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <string>
#include <vector>

#include "../src/modules/strlit_core.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
}

// The 32-bit Lua objects (run_tests.sh) allocate through this hook.
extern "C" void *dp_test_realloc(void *b, size_t, size_t s) {
    if (s == 0) {
        free(b);
        return nullptr;
    }
    return realloc(b, s);
}

static lua_State *L;
static int g_failures;
static long g_compared, g_plain_skipped;

static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static std::string show(const std::string &s) {
    std::string o;
    for (unsigned char c : s) {
        if (c >= 32 && c < 127) o += (char)c;
        else {
            char b[8];
            snprintf(b, sizeof b, "\\%d", c);
            o += b;
        }
    }
    return o;
}

static strlit::Buf g_buf;

// Compares one case; returns false (and prints it) on a difference.
static bool compare(const std::string &s, const std::string &p, const std::string &r) {
    size_t pn = strlen(p.c_str()); // the client's pattern ends at its first zero byte
    if (pn == 0 || !strlit::isPlain(p.c_str(), pn) || memchr(r.data(), '%', r.size())) {
        g_plain_skipped++;
        return true; // not a plain case: the client's code runs
    }
    g_compared++;
    // Lua: gsub
    lua_getglobal(L, "string");
    lua_pushstring(L, "gsub");
    lua_gettable(L, -2);
    lua_pushlstring(L, s.data(), s.size());
    lua_pushlstring(L, p.data(), p.size());
    lua_pushlstring(L, r.data(), r.size());
    if (lua_pcall(L, 3, 2, 0) != 0) {
        printf("    Lua error on gsub [%s] [%s] [%s]: %s\n", show(s).c_str(), show(p).c_str(), show(r).c_str(),
               lua_tostring(L, -1));
        lua_settop(L, 0);
        return false;
    }
    std::string want(lua_tostring(L, -2), lua_strlen(L, -2));
    long wantN = (long)lua_tonumber(L, -1);
    lua_settop(L, 0);
    uint32_t n = strlit::gsub(s.data(), s.size(), p.c_str(), pn, r.data(), r.size(), g_buf);
    std::string got(g_buf.data ? g_buf.data : "", g_buf.len);
    bool ok = got == want && (long)n == wantN && !g_buf.failed;

    // Lua: every gfind match, and its start positions, against the iterator logic.
    lua_getglobal(L, "allgfind");
    lua_pushlstring(L, s.data(), s.size());
    lua_pushlstring(L, p.data(), p.size());
    lua_pcall(L, 2, 1, 0);
    std::string wantG(lua_tostring(L, -1), lua_strlen(L, -1));
    lua_settop(L, 0);
    std::string gotG;
    size_t pos = 0;
    for (;;) { // plainGfind in perf_strings.cpp, one call per iteration
        if (pos > s.size()) break;
        ptrdiff_t q = strlit::find(s.data(), s.size(), pos, p.c_str(), pn);
        if (q < 0) break;
        pos = (size_t)q + pn;
        gotG += std::to_string(q) + ":" + std::string(s.data() + q, pn) + "|";
    }
    ok = ok && gotG == wantG;
    if (!ok && g_failures < 20)
        printf("    DIFF s=[%s] p=[%s] r=[%s]: gsub Lua [%s] %ld, ours [%s] %u; gfind Lua [%s] ours [%s]\n",
               show(s).c_str(), show(p).c_str(), show(r).c_str(), show(want).c_str(), wantN, show(got).c_str(), n,
               show(wantG).c_str(), show(gotG).c_str());
    return ok;
}

static uint32_t g_seed = 12345;
static uint32_t rnd(uint32_t n) {
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 16) % n;
}
static std::string randStr(const char *alphabet, size_t an, size_t maxLen) {
    std::string s;
    size_t n = rnd((uint32_t)maxLen + 1);
    for (size_t i = 0; i < n; i++) s += alphabet[rnd((uint32_t)an)];
    return s;
}

int main(int argc, char **argv) {
    long fuzz = argc > 1 ? atol(argv[1]) : 200000;
    printf("test_strlit\n");
    L = lua_open();
    luaopen_base(L);
    luaopen_string(L);
    // Every gfind match with its 0-based start (found through string.find on the
    // match, since gfind gives no position): "start:match|..."
    const char *helper =
        "function allgfind(s, p)\n"
        "  local out, from = {}, 1\n"
        "  for m in string.gfind(s, p) do\n"
        "    local a = string.find(s, m, from, true)\n"
        "    table.insert(out, (a - 1) .. ':' .. m .. '|')\n"
        "    from = a + string.len(m)\n"
        "  end\n"
        "  return table.concat(out)\n"
        "end\n";
    luaopen_table(L);
    if (luaL_loadbuffer(L, helper, strlen(helper), "helper") || lua_pcall(L, 0, 0, 0)) {
        printf("helper: %s\n", lua_tostring(L, -1));
        return 1;
    }

    // Plain or not.
    check("',' is plain", strlit::isPlain(",", 1));
    check("']' and '^' inside are... ']' plain, '^' not", strlit::isPlain("a]", 2) && !strlit::isPlain("a^", 2));
    const char *magic = "^$*+?.([%-)";
    bool all = true;
    for (const char *m = magic; *m; m++) all &= !strlit::isPlain(m, 1);
    check("every special character (and ')') is not plain", all);

    struct Case {
        std::string s, p, r;
    };
    std::vector<Case> cases = {
        {"a,b,,c", ",", ""},
        {"a,b,,c", ",", ";"},
        {"aaaa", "aa", "b"},            // non-overlapping, left to right
        {"aaa", "aa", "xyz"},
        {"", "a", "b"},                 // empty subject
        {"abc", "abcd", "x"},           // pattern longer than the subject
        {"abc", "abc", ""},             // whole subject
        {"hello world", "o", "0"},
        {"a]b]c", "]", "["},
        {"line1\nline2\n", "\n", " "},
        {std::string("a\0b\0c", 5), std::string("\0", 1), "x"}, // pattern is empty as a C string: skipped
        {std::string("a\0b\0c", 5), "b", "B"},                  // zero bytes in the subject
        {std::string("ab\0cd", 5), std::string("b\0zz", 4), "X"}, // pattern cut at its zero byte: "b"
        {"Name-Realm", "Realm", ""},
        {"|cffff0000red|r text", "|r", ""},
        {"x", "x", "%%"},              // '%' in the replacement: skipped (client's code)
    };
    bool ok = true;
    for (const Case &c : cases) ok &= compare(c.s, c.p, c.r);
    check("hand-written cases match Lua 5.0.3", ok);

    // Fuzz: small alphabets so matches, overlaps and zero bytes are frequent.
    static const char subjA[] = {'a', 'b', ',', ']', ' ', '\0', '|', 'x'};
    static const char patA[] = {'a', 'b', ',', ']', ' ', '\0', '|'};
    long bad = 0;
    for (long i = 0; i < fuzz; i++) {
        std::string s = randStr(subjA, sizeof subjA, 40);
        std::string p = randStr(patA, sizeof patA, 4);
        std::string r = randStr("xyz,", 4, 3);
        if (!compare(s, p, r)) bad++;
    }
    printf("    fuzz: %ld cases, %ld compared, %ld not plain (client's code), %ld differences\n", fuzz, g_compared,
           g_plain_skipped, bad);
    check("fuzz: no difference with Lua 5.0.3", bad == 0);

    // Long subject: one pass, same result.
    std::string big;
    for (int i = 0; i < 200000; i++) big += "abc,def;";
    ok = compare(big, ",", "") && compare(big, "def;", "D") && compare(big, "zzz", "y");
    check("200,000 x 8 bytes subject", ok);

    // Timing (host, informative): a combat-log-like line, the matcher vs the plain search.
    {
        const char *line = "Your Fireball hits Molten Giant for 3478 Fire damage. (1159 resisted)";
        const int N = 200000;
        const char *bench =
            "function bench(s, n)\n"
            "  local gsub = string.gsub\n"
            "  for i = 1, n do gsub(s, ' damage', '') end\n"
            "end\n";
        if (luaL_loadbuffer(L, bench, strlen(bench), "bench") || lua_pcall(L, 0, 0, 0))
            printf("bench: %s\n", lua_tostring(L, -1));
        lua_getglobal(L, "bench");
        lua_pushstring(L, line);
        lua_pushnumber(L, N);
        clock_t t0 = clock();
        if (lua_pcall(L, 2, 0, 0)) printf("bench: %s\n", lua_tostring(L, -1));
        double lua_ms = (clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
        t0 = clock();
        size_t sink = 0;
        for (int i = 0; i < N; i++) {
            strlit::gsub(line, strlen(line), " damage", 7, "", 0, g_buf);
            sink += g_buf.len;
        }
        double ours_ms = (clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
        printf("    %d x gsub(line, \" damage\", \"\") on a %d-byte line: Lua matcher %.0f ms, plain search %.0f ms "
               "(%zu)\n", N, (int)strlen(line), lua_ms, ours_ms, sink / N);
    }

    lua_close(L);
    printf(g_failures ? "test_strlit: %d FAILED\n" : "test_strlit: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
