// UI draw merge (0.9.65): CRenderBatch draw (0x76FB00) issues one draw call
// for each run of consecutive entries with the same texture, blend and shader
// state instead of one per textured region. Same entries, same order, same
// states: see uimerge_core.h and docs/ui-batch-merge.md.
//
//   0x76FB00  __thiscall(CRenderBatch *), no return value
//
// The detour is the whole function: the entry loop (uimerge::drawEntries),
// then the batch's text (0x5C1EF0) and its draw callbacks (list at +0x24; the
// world frame's 0x482D70 is one), as the client does. Installed at startup
// when the client's bytes match (it chains behind another DLL's jump); then
// `uimerge` (ducielperf.cfg / settings window) switches the merge live: off
// draws entry by entry through the same code, so a DXVK_HUD draw-call reading
// can be compared at once. uimerge=-1: not installed.
//
// Frame counter uiQuads (with the counters on): time = the entries and text of
// every UI batch (not the callbacks, so not the world), calls = draw calls
// issued for entries, bytes = entries (quads). calls / bytes = how much the
// merge saved.
//
// Lua:
//   DucielPerf_GetUiMergeStats([t]) -> t
//       installed, on, batches, quads, draws, merged (since startup)
#include "../core/core.h"
#include "../core/lua.h"
#include "framestats.h"
#include "perf.h"
#include "uimerge_bytes.h"
#include "uimerge_core.h"

namespace perf {

Switch g_sw_uimerge;

namespace {

constexpr uintptr_t ADDR_RENDER = 0x76FB00;
const void *const k_normal = (const void *)0xCF4CF4;         // the one normal all UI quads share
const uint16_t *const k_quad_idx = (const uint16_t *)0x878CDC; // 0, 1, 2, 3

typedef void(__cdecl *VoidFn)();                                    // ecx set inside
typedef void(__fastcall *RsIntFn)(uint32_t rs, int32_t v);         // 0x589E60
typedef void(__fastcall *RsPtrFn)(uint32_t rs, uint32_t v);        // 0x589E80
typedef void(__fastcall *LockFn)(uint32_t count, const void *pos, uint32_t pos_stride, const void *normal,
                                 uint32_t normal_stride, const void *color, uint32_t color_stride, uint32_t,
                                 uint32_t, const void *uv, uint32_t uv_stride, uint32_t, uint32_t); // 0x58A2A0
typedef void(__fastcall *DrawFn)(uint32_t prim, uint32_t count, const uint16_t *idx);     // 0x58A2E0
typedef void(__fastcall *ThisFn)(uint32_t self, int edx);

const VoidFn gxPush = (VoidFn)0x589F40, gxPop = (VoidFn)0x589F50, gxUnlock = (VoidFn)0x58A340;
const RsIntFn rsInt = (RsIntFn)0x589E60;
const RsPtrFn rsPtr = (RsPtrFn)0x589E80;
const LockFn gxLock = (LockFn)0x58A2A0;
const DrawFn gxDraw = (DrawFn)0x58A2E0;
const ThisFn stringsDraw = (ThisFn)0x5C1EF0; // CGxStringBatch render

ThisFn o_render;
bool g_foreign; // 0x76FB00 started with another DLL's jump: off goes through it
uimerge::Scratch g_scratch;
uimerge::Stats g_stats;

struct Gx {
    void setPtr(uint32_t rs, uint32_t v) { rsPtr(rs, v); }
    void setInt(uint32_t rs, int32_t v) { rsInt(rs, v); }
    void drawQuad(const uimerge::Entry &e) {
        gxLock(4, e.pos, 12, k_normal, 0, e.color, e.colorStride, 0, 0, e.uv, 8, 0, 0);
        gxDraw(uimerge::GX_TRIANGLE_STRIP, 4, k_quad_idx);
        gxUnlock();
    }
    void drawList(uint32_t quads, const float *pos, const uint32_t *color, const float *uv, const uint16_t *idx) {
        gxLock(quads * 4, pos, 12, k_normal, 0, color, color ? 4 : 0, 0, 0, uv, 8, 0, 0);
        gxDraw(uimerge::GX_TRIANGLES, quads * 6, idx);
        gxUnlock();
    }
};

void __fastcall renderDetour(uint32_t batch, int edx) {
    if (!batch) return o_render(batch, edx);
    if (g_foreign && !g_sw_uimerge.on) {
        const uint32_t n = *(const uint32_t *)(batch + 0x0C);
        fstats::add(fstats::UI_QUADS, n, n); // the client's: one draw per entry (time not counted: it has the callbacks)
        return o_render(batch, edx);
    }
    const int64_t t = fstats::begin();
    const uint32_t n = *(const uint32_t *)(batch + 0x0C);
    const uint64_t draws0 = g_stats.draws;
    if (n) {
        const uimerge::Entry *e = *(const uimerge::Entry *const *)(batch + 0x10);
        Gx gx;
        gxPush();
        rsInt(0x0E, 0);
        rsInt(0x0F, 0);
        rsInt(0x10, 0);
        rsInt(0x12, 0);
        uimerge::drawEntries(e, n, gx, g_sw_uimerge.on, g_scratch, g_stats);
        gxPop();
    }
    const uint32_t strings = *(const uint32_t *)(batch + 0x18);
    if (strings) stringsDraw(strings, 0);
    if (t) fstats::add(fstats::UI_QUADS, (uint32_t)(g_stats.draws - draws0), n, t);
    // Draw callbacks: node +4 next, +8 function (__thiscall), +0xC its object;
    // the list ends at a null or tagged (bit 0) link.
    for (uint32_t node = *(const uint32_t *)(batch + 0x24); node && !(node & 1);
         node = *(const uint32_t *)(node + 4))
        ((ThisFn) * (const uint32_t *)(node + 8))(*(const uint32_t *)(node + 0xC), 0);
}

bool codeOk() {
    bool ok = true;
    for (const uimerge::Region &r : uimerge::k_regions) {
        const uint8_t *p = (const uint8_t *)(uintptr_t)r.addr;
        int at = uimerge::checkRegion(r, p);
        if (at >= 0) {
            LOG("uimerge: code at 0x%08X+0x%X is not the client's (%02X, expected %02X)", r.addr, at, p[at],
                r.code[at]);
            ok = false;
        }
    }
    return ok;
}

int __fastcall luaStats(lua_State L) {
    using lua::setField;
    lua::statsTable(L);
    const uimerge::Stats &s = g_stats;
    setField(L, 1, "installed", g_sw_uimerge.installed ? 1 : 0);
    setField(L, 1, "on", g_sw_uimerge.active() ? 1 : 0);
    setField(L, 1, "batches", (double)s.batches);
    setField(L, 1, "quads", (double)s.quads);
    setField(L, 1, "draws", (double)s.draws);
    setField(L, 1, "merged", (double)s.merged);
    return 1;
}

} // namespace

bool installUiMerge() {
    const int cfg = config_int("uimerge", 1);
    if (cfg < 0) {
        LOG("perf: uimerge not installed (uimerge=-1 in ducielperf.cfg)");
        return false;
    }
    uimerge::initIndices(g_scratch);
    g_foreign = *(const uint8_t *)ADDR_RENDER == 0xE9;
    if (g_foreign)
        LOG("uimerge: 0x76FB00 is already detoured by another DLL: off calls it, on replaces the whole function "
            "(that DLL's detour is skipped while uimerge is on)");
    if (!codeOk() || !hook(ADDR_RENDER, &renderDetour, &o_render, "CRenderBatch_Draw")) {
        LOG("uimerge: client code differs (other patch or client build): not installed");
        return false;
    }
    g_sw_uimerge.installed = true;
    g_sw_uimerge.on = cfg != 0;
    LOG("uimerge: installed, %s", g_sw_uimerge.on ? "on (merged UI draws)" : "off (one draw per region)");
    return true;
}

bool setUiMerge(bool on) {
    if (!g_sw_uimerge.installed) return !on;
    if (on != g_sw_uimerge.on) {
        g_sw_uimerge.on = on;
        const uimerge::Stats &s = g_stats;
        LOG("uimerge: %s (so far: %llu batches, %llu quads, %llu draws, %llu merged)", on ? "on" : "off",
            (unsigned long long)s.batches, (unsigned long long)s.quads, (unsigned long long)s.draws,
            (unsigned long long)s.merged);
    }
    return true;
}

void registerUiMergeLua() { lua::registerFunction("DucielPerf_GetUiMergeStats", &luaStats); }

} // namespace perf
