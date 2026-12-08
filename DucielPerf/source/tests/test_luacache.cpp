// Test for the compiled Lua cache (src/modules/luacache_core.h) against stock
// Lua 5.0.3 (32-bit, the client's layout): the dumper must write exactly what
// stock lua_dump writes, and loading it back must give the same function.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

#include "../src/modules/luacache_core.h"

extern "C" {
#include "lauxlib.h"
#include "lua.h"
}

extern "C" void *dp_test_realloc(void *b, size_t, size_t s) {
    if (s == 0) {
        free(b);
        return nullptr;
    }
    return realloc(b, s);
}

using namespace luacache;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static std::string g_out;
static int writer(lua_State *, const void *p, size_t n, void *) {
    g_out.append((const char *)p, n);
    return 0;
}

// Compile `src` as `name`; returns the stock dump, fills mine.
static bool both(lua_State *L, const std::string &src, const char *name, std::string &stock, Buf &mine) {
    if (luaL_loadbuffer(L, src.data(), src.size(), name) != 0) {
        printf("    compile error: %s\n", lua_tostring(L, -1));
        lua_settop(L, 0);
        return false;
    }
    g_out.clear();
    lua_dump(L, writer, nullptr);
    stock = g_out;
    const void *f = topProto(L);
    return f && dump(f, mine);
}

int main() {
    printf("test_luacache\n");
    lua_State *L = lua_open();
    // Every kind of constant and statement, nested functions, upvalues, varargs, locals.
    std::string src =
        "local a, b = 1, 2.5\nlocal s = \"str\\0ing\"\nT = { x = 1, [2] = 'y', { nested = true }, n = nil }\n"
        "local function up(c) return function(...) local d = a + c; return d, arg, s end end\n"
        "for i = 1, 3 do T[i] = up(i) end\nfor k, v in pairs(T) do end\nwhile false do end\n"
        "repeat local z = 1 until true\nif a < b then a = -b elseif a == b then a = not a else a = nil end\n"
        "local t = {}; t.m = function(self, x) return self, x .. 'z', x * 3, x ^ 2 end\n"
        "return up, 1e300, -0.0, 123456789012\n";
    std::string stock;
    Buf mine;
    check("compile and dump", both(L, src, "@Interface\\AddOns\\X\\x.lua", stock, mine));
    check("same bytes as stock lua_dump", mine.n > 100 && mine.n == stock.size() && memcmp(mine.p, stock.data(), mine.n) == 0);

    // Load it back: same function.
    const void *orig = topProto(L);
    check("loads back", luaL_loadbuffer(L, (const char *)mine.p, mine.n, "@Interface\\AddOns\\X\\x.lua") == 0);
    const void *back = topProto(L);
    check("same function after reload", orig && back && orig != back && sameProto(orig, back));
    lua_settop(L, 0);
    mine.release();

    // A large table file like pfQuest's databases.
    std::string db = "pfDB = pfDB or {}\npfDB['items'] = {\n";
    for (int i = 0; i < 20000; i++)
        db += "  [" + std::to_string(i) + "] = { [\"U\"] = { [" + std::to_string(i * 7) + "] = " +
              std::to_string(i % 100) + ".5 }, [\"O\"] = { \"name" + std::to_string(i) + "\" } },\n";
    db += "}\n";
    check("large table file: same bytes", both(L, db, "@db.lua", stock, mine) && mine.n == stock.size() &&
                                              memcmp(mine.p, stock.data(), mine.n) == 0);
    const void *dbOrig = topProto(L);
    luaL_loadbuffer(L, (const char *)mine.p, mine.n, "@db.lua");
    check("large table file: same function after reload", sameProto(dbOrig, topProto(L)));
    lua_settop(L, 0);
    mine.release();

    // Different code, constants or source are told apart.
    luaL_loadbuffer(L, "return 1", 8, "@a");
    luaL_loadbuffer(L, "return 2", 8, "@a");
    const void *two = topProto(L);
    lua_settop(L, 1);
    const void *one = topProto(L);
    check("different constant: not the same", !sameProto(one, two));
    luaL_loadbuffer(L, "return 1", 8, "@b");
    check("different source name: not the same", !sameProto(one, topProto(L)));
    luaL_loadbuffer(L, "local x = 1 return x", 20, "@a");
    check("different code: not the same", !sameProto(one, topProto(L)));
    lua_settop(L, 0);

    // Keys, file header, what is cached.
    uint64_t k1 = key("abc", 3, "@A\\b.lua"), k2 = key("abd", 3, "@A\\b.lua"), k3 = key("abc", 3, "@A\\c.lua");
    check("key: content and name matter, case and '/' do not",
          k1 != k2 && k1 != k3 && k1 == key("abc", 3, "@a/B.LUA") && key("", 0, "@x") != 0);
    std::string file(sizeof(FileHeader), 0);
    FileHeader h;
    makeHeader(h, k1, 3, 10);
    memcpy(&file[0], &h, sizeof h);
    file += std::string("\x1B" "Lua", 4) + std::string(6, 'x');
    check("header accepted", headerOk(file.data(), file.size(), k1, 3));
    check("header: other key, size or truncated rejected",
          !headerOk(file.data(), file.size(), k2, 3) && !headerOk(file.data(), file.size(), k1, 4) &&
              !headerOk(file.data(), file.size() - 1, k1, 3) && !headerOk(file.data(), 8, k1, 3));
    std::string big(70000, 'x');
    std::string bin = std::string("\x1B" "Lua", 4) + big;
    check("cacheable: big addon files only",
          cacheable(big.data(), big.size(), "@Interface\\AddOns\\pfQuest\\db\\items.lua", 32768) &&
              !cacheable(big.data(), 100, "@Interface\\x.lua", 32768) &&
              !cacheable(big.data(), big.size(), "=stdin", 32768) &&
              !cacheable(big.data(), big.size(), "@WTF\\Account\\A\\SavedVariables\\x.lua", 32768) &&
              !cacheable(big.data(), big.size(), "@wtf/x.lua", 32768) &&
              !cacheable(bin.data(), bin.size(), "@x", 32768));
    lua_close(L);
    printf(g_failures ? "FAILED (%d)\n" : "all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
