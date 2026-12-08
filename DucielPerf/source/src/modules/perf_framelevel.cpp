// One-pass frame-level compaction (see framelevel_core.h).
//
//   0x764EB0  CSimpleTop gap closing   __thiscall(top, strata), ret 4
//             only caller: frame raise 0x7650F0 (toplevel frame shown / raised)
//   0x76A4F0  frame level setter       __thiscall(frame, level, recurse), ret 8
// CSimpleTop: strata buckets at +0xCD4 (8 pointers; bucket +0x08 level count,
// +0x14 per-level lists, list head at +0x14 of each), frame list head at
// +0xCC4 with the link offset at +0xCBC. Frame: strata +0xC0, level +0xC4.
// A list pointer with bit 0 set (or null) ends a list.
//
// Switch off with "framelevel=0" in ducielperf.cfg.
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "framelevel_core.h"
#include "perf.h"
#include "../core/timing.h"

namespace perf {
namespace {

constexpr uintptr_t ADDR_COMPACT = 0x764EB0;
constexpr uintptr_t ADDR_SET_LEVEL = 0x76A4F0;

inline uint32_t rd(uintptr_t a) { return *(const uint32_t *)a; }
inline bool listEnd(uint32_t p) { return p == 0 || (p & 1); }

struct ClientApi {
    typedef uintptr_t Top;
    typedef uintptr_t Frame;
    static uintptr_t bucket(Top t, int s) { return rd(t + 0xCD4 + 4 * s); }
    static uint32_t count(Top t, int s) { return rd(bucket(t, s) + 0x08); }
    static void setCount(Top t, int s, uint32_t n) { *(uint32_t *)(bucket(t, s) + 0x08) = n; }
    static bool listUsed(Top t, int s, uint32_t lvl) {
        uint32_t list = rd(rd(bucket(t, s) + 0x14) + 4 * lvl);
        return !listEnd(rd(list + 0x14));
    }
    static Frame first(Top t) {
        uint32_t f = rd(t + 0xCC4);
        return listEnd(f) ? 0 : f;
    }
    static Frame next(Top t, Frame f) {
        uint32_t n = rd(rd(t + 0xCBC) + f + 4);
        return listEnd(n) ? 0 : n;
    }
    static int strata(Frame f) { return (int)rd(f + 0xC0); }
    static uint32_t level(Frame f) { return rd(f + 0xC4); }
    static void setLevel(Frame f, uint32_t lvl) {
        fn<void(__fastcall *)(uintptr_t, int, uint32_t, uint32_t)>(ADDR_SET_LEVEL)(f, 0, lvl, 0);
    }
    static void *grow(void *p, size_t bytes) {
        HANDLE h = GetProcessHeap();
        return p ? HeapReAlloc(h, 0, p, bytes) : HeapAlloc(h, 0, bytes);
    }
};

framelevel::Compactor<ClientApi> g_compactor;
typedef void(__fastcall *CompactFn)(uintptr_t top, int edx, int strata);
CompactFn o_compact;
bool g_installed;
int64_t g_freq = 1, g_total_ticks, g_max_ticks;

void __fastcall compactDetour(uintptr_t top, int edx, int strata) {
    const int64_t a = timing::now();
    if (!g_sw_framelevel.on || strata < 0 || strata > 7 || !g_compactor.compact(top, strata)) o_compact(top, edx, strata);
    int64_t d = timing::now() - a;
    g_total_ticks += d;
    if (d > g_max_ticks) g_max_ticks = d;
}

// DucielPerf_GetFrameLevelStats() -> calls, fallbacks, framesMoved, totalMs, maxMs, framesInList
int __fastcall luaFrameLevelStats(lua_State L) {
    lua::pushnumber(L, (double)g_compactor.calls);
    lua::pushnumber(L, (double)g_compactor.fallbacks);
    lua::pushnumber(L, (double)g_compactor.moved);
    lua::pushnumber(L, (double)g_total_ticks * 1000.0 / (double)g_freq);
    lua::pushnumber(L, (double)g_max_ticks * 1000.0 / (double)g_freq);
    lua::pushnumber(L, (double)g_compactor.last_frames);
    return 6;
}

} // namespace

Switch g_sw_framelevel;

bool installFrameLevel() {
    if (!config_int("framelevel", 1)) {
        LOG("perf: frame-level compaction left unchanged (framelevel=0 in ducielperf.cfg)");
        return false;
    }
    static const uint8_t k_compact[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x53, 0x56, 0x8B, 0x75, 0x08};
    if (memcmp((const void *)ADDR_COMPACT, k_compact, sizeof k_compact) != 0) {
        LOG("perf: frame-level compaction is not the client's original code (patched by another DLL?); left unchanged");
        return false;
    }
    g_freq = timing::freq();
    if (!hook(ADDR_COMPACT, &compactDetour, &o_compact, "FrameLevelCompact")) return false;
    g_installed = true;
    g_sw_framelevel.installed = g_sw_framelevel.on = true;
    return true;
}

void registerFrameLevelLua() {
    if (g_installed) lua::registerFunction("DucielPerf_GetFrameLevelStats", &luaFrameLevelStats);
}

} // namespace perf
