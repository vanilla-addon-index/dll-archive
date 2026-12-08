// capianim (docs/hook-map.md section 7): counts what ClassicAPI's per-frame animation-group update walks
// (capianim_core.h has the layout). Read-only: nothing in ClassicAPI is patched or
// called; the counts come from DucielPerf's own CSimpleFrame::OnLayerUpdate detour
// (framestats, outside ClassicAPI's) and a read of ClassicAPI's group map once a frame.
//
// ducielperf.cfg: capi_count=1 (default 0; needs framestats counting on). Counters
// (calls / bytes per frame; no time):
//   capiWalk    calls = regions ClassicAPI looks up, bytes = OnLayerUpdate calls (frames)
//   capiHits    calls = lookups found in its map (frames + regions), bytes = groups in them
//   capiMap     calls = map entries, bytes = entries owned by a region ([+0x289B2C])
//   capiGroups  calls = groups in the map, bytes = of those playing
// The lookups add a little time to uiOnUpdate while on: compare timings with it off.
//
// Second measurement (capi_cbtime=1, default 0; measuring only): DucielPerf.lua wraps
// ClassicAPI's EventRegistry and pfUI.events dispatch to time each event and each
// callback (GlobalCallbackRegistry.lua:25 is the OnEvent of every such registry).
// Lua helpers for it:
//   DucielPerf_Clock() -> ms (QueryPerformanceCounter)
//   DucielPerf_FuncSource(f) -> "source:line" of a Lua function, or nil
//   DucielPerf_CbTimeOn() -> capi_cbtime from ducielperf.cfg
// The benchmark calls the global DucielPerf_CbTimeFlush() at its window's end.
// Investigation tool: compiled only in diag builds (./build.sh diag, DP_DIAG); the
// header gives empty stand-ins otherwise.
#ifdef DP_DIAG
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "../core/timing.h"
#include "luacache_core.h"
#include "capianim.h"
#include "capianim_core.h"
#include "framestats.h"

namespace capianim {
namespace {

uint32_t g_base;
bool g_on;
bool g_dump_pending; // capi_dump=1
struct Acc { // since the last log line (every 2000 frames)
    uint64_t frames, updates, regions, hits, hit_groups, hit_playing, groups, playing;
} g_acc;
KeySet *g_set;
uint32_t g_map_size, g_region_entries;

bool rdDirect(uint32_t va, uint32_t *out) {
    if (va < 0x10000) return false;
    *out = *(const volatile uint32_t *)va;
    return true;
}

bool bytesAt(uint32_t va, const uint8_t *b, size_t n) { return memcmp((const void *)va, b, n) == 0; }

bool checkBuild(uint32_t base) {
    auto abs32 = [&](uint8_t *p, uint32_t off) { uint32_t v = base + off; memcpy(p, &v, 4); };
    uint8_t gate_size[7] = {0x83, 0x3D, 0, 0, 0, 0, 0x00};     // cmp [map size],0     +0x10885C
    uint8_t gate_regions[7] = {0x83, 0x3D, 0, 0, 0, 0, 0x00};  // cmp [region count],0 +0x10887A
    const uint8_t walk[6] = {0x8B, 0x9B, 0xB8, 0x01, 0x00, 0x00}; // mov ebx,[ebx+0x1B8] +0x108885
    uint8_t map_this[5] = {0xB9, 0, 0, 0, 0};                  // mov ecx,map           +0x1084EB
    abs32(gate_size + 2, 0x289AF4);
    abs32(gate_regions + 2, 0x289B2C);
    abs32(map_this + 1, 0x289AEC);
    return bytesAt(base + 0x10885C, gate_size, 7) && bytesAt(base + 0x10887A, gate_regions, 7) &&
           bytesAt(base + 0x108885, walk, 6) && bytesAt(base + 0x1084EB, map_this, 5);
}

} // namespace

bool on() { return g_on; }

void install() {
    g_dump_pending = config_int("capi_dump", 0) != 0; // goal 3: UnitXP_SP3 image to Logs (once)
    if (!config_int("capi_count", 0)) return;
    HMODULE m = GetModuleHandleA("ClassicAPI.dll");
    if (!m) { LOG("capianim: ClassicAPI.dll not loaded: off"); return; }
    g_base = (uint32_t)(uintptr_t)m;
    if (!checkBuild(g_base)) { LOG("capianim: ClassicAPI.dll is not the build of 23 Nov 2026 (bytes differ): off"); return; }
    g_set = (KeySet *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(KeySet));
    if (!g_set) return;
    g_on = true;
    LOG("capianim: on (ClassicAPI.dll at 0x%08X; counters capiWalk, capiHits, capiMap, capiGroups)", g_base);
}

// After the client's (and ClassicAPI's) OnLayerUpdate of one frame, main thread.
void onFrame(uint32_t frame) {
    if (!g_on || !fstats::g_counting) return;
    WalkStats w = {};
    walkFrame(&rdDirect, frame, g_map_size != 0, (int32_t)g_region_entries > 0, *g_set, w);
    fstats::add(fstats::CAPI_WALK, w.regions, 1);
    if (w.hits) fstats::add(fstats::CAPI_HITS, w.hits, w.hit_groups);
    g_acc.updates++, g_acc.regions += w.regions, g_acc.hits += w.hits, g_acc.hit_groups += w.hit_groups,
        g_acc.hit_playing += w.hit_playing;
}

namespace {
// Third: capi_dump=1 writes UnitXP_SP3.dll's image as mapped (unpacked by its UPX stub) to
// <WoW>\Logs\UnitXP_SP3.mem once, at the first frame: RVA = file offset, for offline disassembly.
// Pages that cannot be read are written as zeros. Nothing in the module is changed.
void dumpModule(const char *name) {
    HMODULE m = GetModuleHandleA(name);
    if (!m) { LOG("capianim: dump: %s not loaded", name); return; }
    const uint8_t *base = (const uint8_t *)m;
    const IMAGE_NT_HEADERS32 *nt = (const IMAGE_NT_HEADERS32 *)(base + ((const IMAGE_DOS_HEADER *)base)->e_lfanew);
    uint32_t size = nt->OptionalHeader.SizeOfImage;
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH - 64);
    char *slash = n ? strrchr(path, '\\') : nullptr;
    if (!slash) return;
    snprintf(slash + 1, 64, "Logs\\%.*s.mem", (int)strlen(name) - 4, name);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { LOG("capianim: dump: cannot write %s", path); return; }
    static uint8_t zero[4096];
    uint32_t bad = 0;
    for (uint32_t off = 0; off < size; off += 4096) {
        MEMORY_BASIC_INFORMATION mbi;
        bool ok = VirtualQuery(base + off, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT &&
                  !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
        DWORD w;
        WriteFile(f, ok ? base + off : zero, 4096, &w, nullptr);
        if (!ok) bad++;
    }
    CloseHandle(f);
    LOG("capianim: dump: %s at 0x%08X, 0x%X bytes, %u pages unreadable -> %s", name, (uint32_t)(uintptr_t)m, size,
        bad, path);
}
} // namespace

// Once a frame, before the frame's counters are closed: the map as the next frame will see it.
void onFrameEnd() {
    if (g_dump_pending) {
        g_dump_pending = false;
        dumpModule("UnitXP_SP3.dll");
    }
    if (!g_on) return;
    // Goal 4: ClassicAPI's object -> addon map (+0x231D88, a flat hash map; header dwords +0x10, +0x14),
    // every 2000 frames to the log, to see its size over a session.
    uint32_t head = 0;
    rdDirect(g_base + 0x289AF0, &head);
    rdDirect(g_base + 0x289AF4, &g_map_size);
    rdDirect(g_base + 0x289B2C, &g_region_entries);
    MapStats s = readMap(&rdDirect, head, g_map_size, *g_set);
    static uint32_t logged;
    if ((s.bad || g_set->overflow) && logged++ < 3)
        LOG("capianim: map read: %u entries, %u bad, overflow %d", s.entries, s.bad, (int)g_set->overflow);
    fstats::add(fstats::CAPI_MAP, s.entries, g_region_entries);
    fstats::add(fstats::CAPI_GROUPS, s.groups, s.playing);
    g_acc.frames++, g_acc.groups += s.groups, g_acc.playing += s.playing;
    // Every 2000 frames: averages per frame, and (goal 4) ClassicAPI's object -> addon map
    // (+0x231D88, a flat hash map; its header dwords +0x10 and +0x14).
    if (g_acc.frames >= 2000) {
        double f = (double)g_acc.frames;
        uint32_t a = 0, b = 0;
        rdDirect(g_base + 0x231D88 + 0x10, &a);
        rdDirect(g_base + 0x231D88 + 0x14, &b);
        LOG("capianim: per frame: %.0f OnLayerUpdate, %.0f regions looked up, %.1f hits (%.1f groups, %.1f playing); "
            "map %u entries (%u owned by regions), %.1f groups, %.1f playing; owner map +0x10 %u +0x14 %u",
            g_acc.updates / f, g_acc.regions / f, g_acc.hits / f, g_acc.hit_groups / f, g_acc.hit_playing / f,
            s.entries, g_region_entries, g_acc.groups / f, g_acc.playing / f, a, b);
        memset(&g_acc, 0, sizeof g_acc);
    }
}

namespace {
int __fastcall luaClock(lua_State L) {
    lua::pushnumber(L, timing::ms(timing::now()));
    return 1;
}
int __fastcall luaFuncSource(lua_State L) {
    lua::settop(L, 1);
    const void *p = luacache::topProto(L);
    if (!p) return 0;
    const void *src = luacache::rd<const void *>(p, luacache::off::P_SOURCE);
    int line = luacache::rd<int>(p, luacache::off::P_LINEDEFINED);
    char buf[300];
    snprintf(buf, sizeof buf, "%.256s:%d", src ? (const char *)src + luacache::off::TS_DATA : "?", line);
    lua::pushstring(L, buf);
    return 1;
}
int __fastcall luaCbTimeOn(lua_State L) {
    lua::pushnumber(L, config_int("capi_cbtime", 0));
    return 1;
}
} // namespace

void registerLua() {
    lua::registerFunction("DucielPerf_Clock", &luaClock);
    lua::registerFunction("DucielPerf_FuncSource", &luaFuncSource);
    lua::registerFunction("DucielPerf_CbTimeOn", &luaCbTimeOn);
}

namespace {
// A global Lua function without arguments, if DucielPerf.lua defined it (main thread).
void callGlobal(const char *name) {
    lua_State L = lua::getContext();
    if (!L) return;
    int top = lua::gettop(L);
    lua::getglobal(L, name);
    if (lua::type(L, -1) == lua::TFUNCTION) lua::pcall(L, 0, 0, 0);
    lua::settop(L, top);
}
} // namespace

// The benchmark window's start and end.
void resetCbTime() { callGlobal("DucielPerf_CbTimeReset"); }
void flushCbTime() { callGlobal("DucielPerf_CbTimeFlush"); }

} // namespace capianim

#endif // DP_DIAG
