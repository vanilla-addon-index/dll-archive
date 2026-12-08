// WoW 1.12.1 Lua 5.0 C API (game addresses; all __fastcall, L in ECX).
//
// Lua-callable C functions registered with the game are called by the Lua VM
// as `call edi` with L in ECX only (verified at 0x6F61A6), so they must be
// declared:  int __fastcall MyFunc(lua_State L)
#pragma once

#include "game.h"

typedef void *lua_State;
typedef int(__fastcall *lua_CFunction)(lua_State L);

namespace lua {

constexpr int TNIL = 0;
constexpr int TBOOLEAN = 1;
constexpr int TNONE = -1;
constexpr int TNUMBER = 3;
constexpr int TSTRING = 4;
constexpr int TTABLE = 5;
constexpr int TFUNCTION = 6;
constexpr int GLOBALSINDEX = -10001;

struct Reg {
    const char *name;
    lua_CFunction func;
};

inline lua_State getContext() { return fn<lua_State(__fastcall *)()>(0x7040D0)(); }
inline int gettop(lua_State L) { return fn<int(__fastcall *)(lua_State)>(0x6F3070)(L); }
inline void settop(lua_State L, int i) { fn<void(__fastcall *)(lua_State, int)>(0x6F3080)(L, i); }
inline void pop(lua_State L, int n) { settop(L, -n - 1); }
inline void remove(lua_State L, int i) { fn<void(__fastcall *)(lua_State, int)>(0x6F30D0)(L, i); }
inline void insert(lua_State L, int i) { fn<void(__fastcall *)(lua_State, int)>(0x6F31A0)(L, i); }
inline int type(lua_State L, int i) { return fn<int(__fastcall *)(lua_State, int)>(0x6F3400)(L, i); }
inline bool isnumber(lua_State L, int i) { return fn<uint32_t(__fastcall *)(lua_State, int)>(0x6F34D0)(L, i) != 0; }
inline bool isstring(lua_State L, int i) { return fn<uint32_t(__fastcall *)(lua_State, int)>(0x6F3510)(L, i) != 0; }
inline void pushnil(lua_State L) { fn<void(__fastcall *)(lua_State)>(0x6F37F0)(L); }
// lua_pushnumber is __thiscall(L, double): ECX=L, double on the stack, ret 8.
inline void pushnumber(lua_State L, double n) { fn<void(__fastcall *)(lua_State, int, double)>(0x6F3810)(L, 0, n); }
inline void pushstring(lua_State L, const char *s) { fn<void(__fastcall *)(lua_State, const char *)>(0x6F3890)(L, s); }
// 0.9.64: lua_pushboolean (0x6F39F0, TValue tag 1, value != 0) and lua_next (0x6F4450:
// luaH_next 0x6FA2A0, then top + 1 slot, or - 1 at the end). As stock Lua 5.0.
inline void pushboolean(lua_State L, bool b) { fn<void(__fastcall *)(lua_State, int)>(0x6F39F0)(L, b ? 1 : 0); }
inline int next(lua_State L, int i) { return fn<int(__fastcall *)(lua_State, int)>(0x6F4450)(L, i); }
inline double tonumber(lua_State L, int i) { return fn<double(__fastcall *)(lua_State, int)>(0x6F3620)(L, i); }
inline bool toboolean(lua_State L, int i) { return fn<int(__fastcall *)(lua_State, int)>(0x6F3660)(L, i) != 0; }
inline const char *tostring(lua_State L, int i) { return fn<const char *(__fastcall *)(lua_State, int)>(0x6F3690)(L, i); }
inline void newtable(lua_State L) { fn<void(__fastcall *)(lua_State)>(0x6F3C90)(L); }
inline void settable(lua_State L, int i) { fn<void(__fastcall *)(lua_State, int)>(0x6F3E20)(L, i); }
inline void gettable(lua_State L, int i) { fn<void(__fastcall *)(lua_State, int)>(0x6F3A40)(L, i); }
inline void openlib(lua_State L, const char *lib, const Reg *funcs, int nup) {
    fn<void(__fastcall *)(lua_State, const char *, const Reg *, int)>(0x6F4DC0)(L, lib, funcs, nup);
}
// lua_pcall 0x6F41A0: __fastcall(L, nargs, [nresults, errfunc]), ret 8 -> 0 or an error code
// (the error message is then on the stack).
inline int pcall(lua_State L, int nargs, int nresults, int errfunc) {
    return fn<int(__fastcall *)(lua_State, int, int, int)>(0x6F41A0)(L, nargs, nresults, errfunc);
}
// luaL_error-style: __cdecl(L, msg)
inline void error(lua_State L, const char *msg) { fn<void(__cdecl *)(lua_State, const char *)>(0x6F4940)(L, msg); }

inline void getglobal(lua_State L, const char *name) {
    pushstring(L, name);
    gettable(L, GLOBALSINDEX);
}
inline void setglobal(lua_State L, const char *name) {
    pushstring(L, name);
    insert(L, -2);
    settable(L, GLOBALSINDEX);
}

// --- Helpers for the DLL's Lua functions --------------------------------------------

// t[k] = v, with the table at index t (a negative t counts the two pushes: -3 = the top before).
inline void setField(lua_State L, int t, const char *k, double v) {
    pushstring(L, k);
    pushnumber(L, v);
    settable(L, t);
}
inline void setField(lua_State L, int t, const char *k, const char *v) {
    pushstring(L, k);
    pushstring(L, v);
    settable(L, t);
}
// The table on top of the stack.
inline void setField(lua_State L, const char *k, double v) { setField(L, -3, k, v); }
inline void setField(lua_State L, const char *k, const char *v) { setField(L, -3, k, v); }

// Stats functions take an optional table to fill (no garbage when the caller reuses
// it): leaves argument 1 if it is a table, else a new table, alone at index 1.
inline void statsTable(lua_State L) {
    if (type(L, 1) != TTABLE) {
        settop(L, 0);
        newtable(L);
    } else {
        settop(L, 1);
    }
}

// Argument i as an on/off switch: a boolean, or a number (0 = off; nil and other values: off).
inline bool argOn(lua_State L, int i) { return type(L, i) == TBOOLEAN ? toboolean(L, i) : tonumber(L, i) != 0; }

// FrameScript_RegisterFunction: __fastcall(name, func) -> global function.
inline void registerFunction(const char *name, lua_CFunction f) {
    fn<void(__fastcall *)(const char *, lua_CFunction)>(0x704120)(name, f);
}

} // namespace lua
