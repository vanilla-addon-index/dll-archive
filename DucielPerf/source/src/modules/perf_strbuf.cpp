// Garbage-free luaL_Buffer for the client (see strbuf_core.h).
//
// Replaces the client's six luaL_Buffer functions outright (the originals are
// never called). Their internal flush (0x6F5140) and merge (0x6F5170) helpers
// are only reached through these six: WoW.exe has no other callers.
// Users: table.concat, string.rep, string.gsub, string.format, string.lower,
// string.upper, string.char and string.dump (writer).
//
//   luaL_buffinit   0x6F5300  __fastcall(L, B)
//   luaL_prepbuffer 0x6F5120  __fastcall(B) -> B->buffer
//   luaL_addlstring 0x6F51F0  __fastcall(B, s, [l]), ret 4
//   luaL_addstring  0x6F5230  __fastcall(B, s)
//   luaL_pushresult 0x6F5250  __fastcall(B)
//   luaL_addvalue   0x6F5270  __fastcall(B)
// luaL_Buffer (32-bit): +0 p, +4 lvl, +8 L, +0xC buffer[512] (end +0x20C).
//
// Can be switched off with "strbuf=0" in ducielperf.cfg.
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "perf.h"
#include "strbuf_core.h"

namespace perf {
namespace {

struct ClientApi {
    static size_t strlen(void *L, int i) { return fn<size_t(__fastcall *)(void *, int)>(0x6F36E0)(L, i); }
    static const char *tostring(void *L, int i) { return lua::tostring((lua_State)(uintptr_t)L, i); }
    static void pop1(void *L) { lua::settop((lua_State)(uintptr_t)L, -2); }
    static void pushlstring(void *L, const char *s, size_t l) {
        fn<void(__fastcall *)(void *, const char *, size_t)>(0x6F3840)(L, s, l);
    }
    static void outOfMemory(void *L) { lua::error((lua_State)(uintptr_t)L, "not enough memory"); }
    static void *alloc(size_t n) { return HeapAlloc(GetProcessHeap(), 0, n); }
    static void *grow(void *p, size_t n) { return HeapReAlloc(GetProcessHeap(), 0, p, n); }
    static void release(void *p) { HeapFree(GetProcessHeap(), 0, p); }
};

strbuf::Engine<ClientApi> g_engine;
typedef strbuf::Buffer Buf;

void __fastcall buffinitDetour(void *L, Buf *B) { g_engine.buffinit(L, B); }
char *__fastcall prepbufferDetour(Buf *B) { return g_engine.prepbuffer(B); }
void __fastcall addlstringDetour(Buf *B, const char *s, size_t l) { g_engine.addlstring(B, s, l); }
void __fastcall addstringDetour(Buf *B, const char *s) { g_engine.addstring(B, s); }
void __fastcall pushresultDetour(Buf *B) { g_engine.pushresult(B); }
void __fastcall addvalueDetour(Buf *B) { g_engine.addvalue(B); }

void *o_unused[6]; // originals are never called

int __fastcall luaStringBufferStats(lua_State L) {
    lua::pushnumber(L, (double)g_engine.results);
    lua::pushnumber(L, (double)g_engine.spilled_results);
    lua::pushnumber(L, (double)g_engine.spilled_bytes);
    lua::pushnumber(L, (double)g_engine.live());
    return 4;
}

bool g_installed;

} // namespace

bool installStrBuf() {
    if (!config_int("strbuf", 1)) {
        LOG("perf: string buffers left unchanged (strbuf=0 in ducielperf.cfg)");
        return false;
    }
    // All six or none: a mix of original and replacement functions would
    // corrupt strings. Each must still be the client's own code (not patched
    // by another DLL loaded earlier).
    struct Target {
        uintptr_t addr;
        void *detour;
        uint8_t prologue[6];
        const char *name;
    };
    const Target targets[6] = {
        {0x6F5300, (void *)&buffinitDetour, {0x8D, 0x42, 0x0C, 0x89, 0x4A, 0x08}, "luaL_buffinit"},
        {0x6F5120, (void *)&prepbufferDetour, {0x56, 0x8B, 0xF1, 0xE8, 0x18, 0x00}, "luaL_prepbuffer"},
        {0x6F51F0, (void *)&addlstringDetour, {0x55, 0x8B, 0xEC, 0x53, 0x8B, 0x5D}, "luaL_addlstring"},
        {0x6F5230, (void *)&addstringDetour, {0x56, 0x8B, 0xF1, 0x57, 0x83, 0xC9}, "luaL_addstring"},
        {0x6F5250, (void *)&pushresultDetour, {0x56, 0x8B, 0xF1, 0xE8, 0xE8, 0xFE}, "luaL_pushresult"},
        {0x6F5270, (void *)&addvalueDetour, {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08}, "luaL_addvalue"},
    };
    for (const Target &t : targets)
        if (memcmp((const void *)t.addr, t.prologue, sizeof t.prologue) != 0) {
            LOG("perf: %s is not the client's original code (patched by another DLL?); string buffers left "
                "unchanged",
                t.name);
            return false;
        }
    int created = 0;
    for (; created < 6; created++)
        if (!hook_create(targets[created].addr, targets[created].detour, &o_unused[created], targets[created].name))
            break;
    if (created < 6) {
        for (int i = 0; i < created; i++) hook_remove(targets[i].addr);
        LOG("perf: string buffers left unchanged");
        return false;
    }
    g_installed = true;
    return true;
}

bool strbufInstalled() { return g_installed; }

void registerStrBufLua() {
    if (g_installed) lua::registerFunction("DucielPerf_GetStringBufferStats", &luaStringBufferStats);
}

} // namespace perf
