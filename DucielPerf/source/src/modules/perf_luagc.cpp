// Lua garbage collector fixes (luagc_core.h has the analysis).
//
// 0.9.40 weakfix: sweeplist (0x6F7210, __fastcall(L, GCObject **p; int limit), ret 4,
//   returns the number freed) replaced by luagc::sweepList, the same walk with
//   Lua 5.0.3's dead test, so tables that were once weak are freed when they
//   are no longer referenced. Calls the client's freeobj (0x6F7260,
//   __fastcall(L, o)). Live switch: off = the client's sweeplist.
//
// 0.9.41 allocidx: SmallBlockPool::Realloc (0x6FAE90, __fastcall(pool, ptr; size) -> ptr,
//   ret 4) finds the chunk owning a block through a sorted index instead of the
//   client's scan of every chunk (allocidx_core.h). Allocations (ptr 0) and a
//   pool without classes yet go to the client's function; frees and resizes do
//   what the client does with the chunk found:
//     not a pool block: SMemFree / SMemReAlloc (same file/line arguments)
//     free: freelist push (0x6FAFBE)
//     new size fits the class: the same block
//     else: the next class that fits (its allocator 0x6FB1F0) or SMemAlloc,
//           copy the old class's element size, free the old block
//   Only on the thread that first used it (Lua's), else the client's function.
//   Live switch. Check mode (DucielPerf_AllocCheck, /dperf alloccheck): the
//   client's scan also runs on every free/resize and must find the same chunk.
//
// Lua: DucielPerf_GetLuaGcStats([t]) -> t: weakfix (installed/on), freed, zombies
//   (objects freed that the client's Lua 5.0.2 would have kept forever);
//   allocidx (installed/on), frees, resizes, inPlace, moved, foreign (not pool
//   blocks), chunks, rebuilds, checked, mismatches, probes (chunks the client's
//   scan probed for the checked calls)
#include <windows.h>
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "allocidx_core.h"
#include "luagc_core.h"
#include "perf.h"
#include "../core/timing.h"

namespace perf {

Switch g_sw_weakfix, g_sw_allocidx;

namespace {

constexpr uintptr_t ADDR_SWEEPLIST = 0x6F7210;
constexpr uintptr_t FN_FREEOBJ = 0x6F7260;
// push ebp; mov ebp,esp; push ebx; push esi; mov esi,edx; mov edx,[esi]; push edi; xor edi,edi
const uint8_t k_sweep_bytes[] = {0x55, 0x8B, 0xEC, 0x53, 0x56, 0x8B, 0xF2, 0x8B, 0x16, 0x57, 0x33, 0xFF};

typedef uint32_t(__fastcall *SweepFn)(uint32_t L, uint32_t p, int32_t limit);
SweepFn o_sweep;

struct ClientMem {
    uint32_t rd32(uint32_t a) { return *(volatile uint32_t *)(uintptr_t)a; }
    uint8_t rd8(uint32_t a) { return *(volatile uint8_t *)(uintptr_t)a; }
    void wr32(uint32_t a, uint32_t v) { *(volatile uint32_t *)(uintptr_t)a = v; }
    void wr8(uint32_t a, uint8_t v) { *(volatile uint8_t *)(uintptr_t)a = v; }
};

luagc::SweepCount g_count;
uint32_t g_logged_zombies;

uint32_t __fastcall sweepDetour(uint32_t L, uint32_t p, int32_t limit) {
    if (!g_sw_weakfix.on) return o_sweep(L, p, limit);
    ClientMem m;
    uint32_t z0 = g_count.zombies;
    uint32_t n = luagc::sweepList(
        m, p, limit, [L](uint32_t o) { fn<void(__fastcall *)(uint32_t, uint32_t)>(FN_FREEOBJ)(L, o); }, &g_count);
    if (g_count.zombies != z0 && g_logged_zombies < 5) {
        g_logged_zombies++;
        LOG("weakfix: %u once-weak tables freed in one sweep (the client's Lua 5.0.2 would have kept them; %u so far)",
            g_count.zombies - z0, g_count.zombies);
    }
    return n;
}

// --- allocidx (0.9.41) ---------------------------------------------------------------------

constexpr uintptr_t ADDR_REALLOC = 0x6FAE90;
constexpr uintptr_t FN_CLASS_ALLOC = 0x6FB1F0; // __thiscall(class) -> block
constexpr uintptr_t FN_SMEM_ALLOC = 0x6462E0;  // __stdcall(size, file, line, flags)
constexpr uintptr_t FN_SMEM_FREE = 0x646430;   // __stdcall(ptr, file, line, flags)
constexpr uintptr_t FN_SMEM_REALLOC = 0x646320; // __stdcall(ptr, size, file, line, flags)
constexpr uint32_t SRC_FILE = 0x871B30;        // the client's source file name for Storm's leak tracking
// push ebp; mov ebp,esp; sub esp,0xC; test ecx,ecx; push ebx; push esi; mov esi,edx
const uint8_t k_realloc_bytes[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x85, 0xC9, 0x53, 0x56, 0x8B, 0xF2};

typedef uint32_t(__fastcall *ReallocFn)(uint32_t pool, uint32_t ptr, uint32_t size);
ReallocFn o_realloc;

allocidx::Index<ClientMem> g_idx;
DWORD g_lua_thread;
volatile bool g_alloc_check;
struct AllocStats {
    uint32_t frees, resizes, in_place, moved, foreign, checked, mismatches;
    uint64_t probes;
} g_as;

uint32_t __fastcall reallocDetour(uint32_t pool, uint32_t ptr, uint32_t size) {
    if (!g_sw_allocidx.on || !pool || !ptr) return o_realloc(pool, ptr, size);
    if (!g_lua_thread) g_lua_thread = timing::threadId();
    else if (timing::threadId() != g_lua_thread) return o_realloc(pool, ptr, size);
    ClientMem m;
    uint32_t holder = m.rd32(pool + 0x10);
    uint32_t tbl = holder ? m.rd32(holder) : 0;
    if (!tbl) return o_realloc(pool, ptr, size);
    if (!g_idx.fresh(m, tbl)) g_idx.rebuild(m, tbl);
    if (g_idx.overflow) return o_realloc(pool, ptr, size);
    const allocidx::Span *s = g_idx.find(ptr);
    if (g_alloc_check) {
        uint32_t cls = 0, desc = 0, probes = 0;
        bool found = allocidx::linearFind(m, tbl, ptr, &cls, &desc, &probes);
        g_as.checked++;
        g_as.probes += probes;
        if (found != (s != nullptr) || (found && (desc != s->desc || cls != s->cls))) {
            if (++g_as.mismatches <= 20)
                LOG("allocidx: MISMATCH for block 0x%08X: index %s 0x%08X, client's scan %s 0x%08X (client's used)", ptr,
                    s ? "chunk" : "none", s ? s->desc : 0, found ? "chunk" : "none", desc);
            return o_realloc(pool, ptr, size);
        }
    }
    if (!s) { // not a pool block: Storm's heap, as the client does
        g_as.foreign++;
        if (!size) {
            fn<void(__stdcall *)(uint32_t, uint32_t, uint32_t, uint32_t)>(FN_SMEM_FREE)(ptr, SRC_FILE, 0x137, 0);
            return 0;
        }
        return fn<uint32_t(__stdcall *)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)>(FN_SMEM_REALLOC)(
            ptr, size, SRC_FILE, 0x16A, 0);
    }
    uint32_t desc = s->desc, cls = s->cls; // s may move if the class allocator below adds a chunk
    if (!size) {
        g_as.frees++;
        allocidx::freeInChunk(m, desc, ptr);
        return 0;
    }
    g_as.resizes++;
    uint32_t esize = m.rd32(m.rd32(tbl + 4 * cls) + 0x10);
    if (size <= esize) {
        g_as.in_place++;
        return ptr;
    }
    g_as.moved++;
    uint32_t np = 0;
    uint32_t c = cls + 1;
    for (; c < (uint32_t)allocidx::CLASSES; c++) {
        uint32_t cl = m.rd32(tbl + 4 * c);
        if (size <= m.rd32(cl + 0x10)) {
            np = fn<uint32_t(__fastcall *)(uint32_t)>(FN_CLASS_ALLOC)(cl);
            break;
        }
    }
    if (c == (uint32_t)allocidx::CLASSES)
        np = fn<uint32_t(__stdcall *)(uint32_t, uint32_t, uint32_t, uint32_t)>(FN_SMEM_ALLOC)(size, SRC_FILE, 0x15E, 0);
    if (!np) return 0;
    memcpy((void *)(uintptr_t)np, (const void *)(uintptr_t)ptr, esize);
    allocidx::freeInChunk(m, desc, ptr);
    return np;
}

// DucielPerf_AllocCheck([on]) -> 1 or nil (check mode, not saved)
int __fastcall luaAllocCheck(lua_State L) {
    if (g_sw_allocidx.installed && lua::gettop(L) >= 1) {
        bool on = lua::argOn(L, 1);
        if (on != g_alloc_check) {
            g_alloc_check = on;
            LOG("allocidx: check mode %s (%u checked, %u mismatches, %.0f chunks probed per call by the client's scan)",
                on ? "on" : "off", g_as.checked, g_as.mismatches,
                g_as.checked ? (double)g_as.probes / g_as.checked : 0.0);
        }
    }
    if (g_alloc_check) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    return 1;
}

using lua::setField;

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    setField(L, 1, "weakfixInstalled", g_sw_weakfix.installed ? 1 : 0);
    setField(L, 1, "weakfixOn", g_sw_weakfix.active() ? 1 : 0);
    setField(L, 1, "freed", g_count.freed);
    setField(L, 1, "zombies", g_count.zombies);
    setField(L, 1, "allocidxInstalled", g_sw_allocidx.installed ? 1 : 0);
    setField(L, 1, "allocidxOn", g_sw_allocidx.active() ? 1 : 0);
    setField(L, 1, "allocCheck", g_alloc_check ? 1 : 0);
    setField(L, 1, "frees", g_as.frees);
    setField(L, 1, "resizes", g_as.resizes);
    setField(L, 1, "inPlace", g_as.in_place);
    setField(L, 1, "moved", g_as.moved);
    setField(L, 1, "foreign", g_as.foreign);
    setField(L, 1, "chunks", g_idx.n);
    setField(L, 1, "rebuilds", g_idx.rebuilds);
    setField(L, 1, "checked", g_as.checked);
    setField(L, 1, "mismatches", g_as.mismatches);
    setField(L, 1, "probes", (double)g_as.probes);
    return 1;
}

} // namespace

bool installWeakFix() {
    if (!config_int("weakfix", 1)) {
        LOG("perf: weakfix not installed (weakfix=0 in ducielperf.cfg)");
        return false;
    }
    if (memcmp((const void *)ADDR_SWEEPLIST, k_sweep_bytes, sizeof k_sweep_bytes) != 0) {
        LOG("weakfix: sweeplist (0x6F7210) already changed by another DLL: not installed");
        return false;
    }
    if (!hook(ADDR_SWEEPLIST, &sweepDetour, &o_sweep, "sweeplist")) return false;
    g_sw_weakfix.installed = g_sw_weakfix.on = true;
    LOG("weakfix: installed (Lua 5.0.3 dead test in sweeplist)");
    return true;
}

bool installAllocIdx() {
    if (!config_int("allocidx", 1)) {
        LOG("perf: allocidx not installed (allocidx=0 in ducielperf.cfg)");
        return false;
    }
    if (memcmp((const void *)ADDR_REALLOC, k_realloc_bytes, sizeof k_realloc_bytes) != 0) {
        LOG("allocidx: SmallBlockPool::Realloc (0x6FAE90) already changed by another DLL: not installed");
        return false;
    }
    if (!hook(ADDR_REALLOC, &reallocDetour, &o_realloc, "SmallBlockPool::Realloc")) return false;
    g_sw_allocidx.installed = g_sw_allocidx.on = true;
    LOG("allocidx: installed (chunk index for Lua's small-block allocator)");
    return true;
}

bool installLuaGc() {
    bool weak = installWeakFix();
    bool idx = installAllocIdx();
    return weak || idx;
}

void luaGcNewState() {
    if (g_count.freed)
        LOG("weakfix: %u objects swept so far, %u once-weak tables freed that Lua 5.0.2 would have kept", g_count.freed,
            g_count.zombies);
    if (g_as.frees + g_as.resizes)
        LOG("allocidx: %u frees, %u resizes (%u in place, %u moved), %u Storm blocks, %d chunks, %u index rebuilds, "
            "%u checked, %u mismatches",
            g_as.frees, g_as.resizes, g_as.in_place, g_as.moved, g_as.foreign, g_idx.n, g_idx.rebuilds, g_as.checked,
            g_as.mismatches);
}

void registerLuaGcLua() {
    lua::registerFunction("DucielPerf_GetLuaGcStats", &luaStats);
    lua::registerFunction("DucielPerf_AllocCheck", &luaAllocCheck);
}

} // namespace perf
