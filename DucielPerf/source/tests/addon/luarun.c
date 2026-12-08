// Runs Lua 5.0 files in order (base, table, string, math libraries), for tests/addon.
#include <stdio.h>
#include "lua.h"
#include "lualib.h"
#include "lauxlib.h"
int main(int argc, char **argv) {
    lua_State *L = lua_open();
    luaopen_base(L); luaopen_table(L); luaopen_string(L); luaopen_math(L);
    lua_settop(L, 0);
    for (int i = 1; i < argc; i++) {
        if (luaL_loadfile(L, argv[i]) || lua_pcall(L, 0, 0, 0)) { printf("ERROR: %s\n", lua_tostring(L, -1)); return 1; }
    }
    return 0;
}
