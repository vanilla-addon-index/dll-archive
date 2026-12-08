// M2 draw: measuring of wrModels (0.9.66, setting wr_m2, default off). docs/m2-draw.md.
//
// wrModels is CM2Scene draw 0x708900, three passes a frame. Each pass builds a render
// state object (0x70B0E0) and walks a list of 64-byte entries with 0x70B360, which calls
// one handler per entry by its type. The per-entry parts are timed by the site timer
// (framestats.cpp, sites marked m2: MD_*). This module adds what the site timer cannot:
//
//   - the M2 pass flag (fstats::g_m2pass) around 0x70B360 (calls 0x708969 / 0x708985,
//     redirected): the Gx draw internals (MD_GX_*) and the D3D counters below count only
//     inside it, so the UI's and the terrain's draws stay out;
//   - two gauges at the first pass of a frame, read from the scene's entry array
//     (MD_ENTRIES: entries and distinct models; MD_GROUPED: type 2 groups and the batches
//     in them);
//   - IDirect3DDevice9 vtable detours (the device at [[0xC0ED38]+0x38A8], DXVK's d3d9):
//     in the M2 pass, time and calls of the Set* and Draw* calls by kind (D3D_*), and a
//     shadow of every value set (whoever sets it) so a call that sets the value already
//     in place is counted as redundant. D3D_FRAME_DRAWS counts every draw of the frame.
//
// Installed at SceneEnd (main thread, from the second frame) while the frame counters,
// wr_counters and wr_m2 are on; removed at the next SceneEnd once one of them is off
// (a vtable entry or call site that something else changed since is left alone).
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "../core/timing.h"
#include "callsite_core.h"
#include "framestats.h"
#include "m2draw.h"

namespace perf {

namespace {

constexpr uintptr_t WORLD_SCENE = 0xC7B298;
constexpr uintptr_t GX_DEVICE_PTR = 0xC0ED38;       // CGxDevice*
constexpr uintptr_t GX_PRESENT_D3D = 0x5A1910;      // CGxDeviceD3d vtbl[0x68]: it is the D3D device
constexpr uint32_t GX_D3D_DEVICE = 0x38A8;          // CGxDeviceD3d -> IDirect3DDevice9*
constexpr uintptr_t ADDR_PASS = 0x70B360;           // __thiscall(ro, pass, entries, list, count), ret 0x10
constexpr uintptr_t k_passSites[2] = {0x708969, 0x708985};

// CM2Scene (0x707680 builds these, 0x708900 reads them)
constexpr uint32_t S_FRAME = 0x10, S_ENTRY_COUNT = 0x30, S_ENTRIES = 0x34, S_GROUP_COUNT = 0x40, S_GROUPS = 0x44;
constexpr uint32_t E_TYPE = 0x00, E_MODEL = 0x04, E_GROUP_N = 0x20, ENTRY_SIZE = 0x40;

template <class T> inline T &at(uint32_t base, uint32_t off) { return *(T *)(uintptr_t)(base + off); }

// --- The M2 pass flag and the gauges -------------------------------------------------

typedef void(__fastcall *PassFn)(uint32_t ro, uint32_t edx, uint32_t pass, uint32_t entries, uint32_t list,
                                 uint32_t count);
PassFn o_pass[2];
uint32_t g_gaugeFrame = 0xFFFFFFFF;

// Distinct models among the entries: open addressing, cleared by generation.
constexpr uint32_t SET_SIZE = 16384;
uint32_t g_setKey[SET_SIZE], g_setGen[SET_SIZE], g_gen;

void gauges() {
    uint32_t scene = *(const uint32_t *)WORLD_SCENE;
    if (!wow::isValidPtr(scene)) return;
    const uint32_t frame = at<uint32_t>(scene, S_FRAME);
    if (frame == g_gaugeFrame) return;
    g_gaugeFrame = frame;
    const uint32_t n = at<uint32_t>(scene, S_ENTRY_COUNT), data = at<uint32_t>(scene, S_ENTRIES);
    if (!n || n > SET_SIZE / 2 || !wow::isValidPtr(data)) return;
    if (++g_gen == 0) {
        memset(g_setGen, 0, sizeof g_setGen);
        g_gen = 1;
    }
    uint32_t models = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t m = at<uint32_t>(data, i * ENTRY_SIZE + E_MODEL);
        for (uint32_t h = (m >> 4) * 2654435761u >> 18;; h = (h + 1) & (SET_SIZE - 1)) {
            if (g_setGen[h] != g_gen) {
                g_setGen[h] = g_gen;
                g_setKey[h] = m;
                models++;
                break;
            }
            if (g_setKey[h] == m) break;
        }
    }
    fstats::add(fstats::MD_ENTRIES, n, models);
    // The opaque batchable list after 0x707680's grouping (0x70875A..0x7088B5): each
    // index is a type 2 entry whose +0x20 is the number of batches drawn with it.
    const uint32_t gn = at<uint32_t>(scene, S_GROUP_COUNT), gd = at<uint32_t>(scene, S_GROUPS);
    if (!gn || gn > n || !wow::isValidPtr(gd)) return;
    uint32_t groups = 0, batches = 0;
    for (uint32_t i = 0; i < gn; i++) {
        uint32_t idx = at<uint32_t>(gd, i * 4);
        if (idx >= n) continue;
        uint32_t e = data + idx * ENTRY_SIZE;
        if (at<uint32_t>(e, E_TYPE) != 2) continue;
        uint32_t k = at<uint32_t>(e, E_GROUP_N);
        groups++;
        batches += k ? k : 1;
    }
    fstats::add(fstats::MD_GROUPED, groups, batches);
}

template <int I>
void __fastcall passDetour(uint32_t ro, uint32_t, uint32_t pass, uint32_t entries, uint32_t list, uint32_t count) {
    const bool main = timing::threadId() == fstats::g_main_tid;
    if (main) {
        if (fstats::g_counting) gauges();
        fstats::g_m2pass = true;
    }
    o_pass[I](ro, 0, pass, entries, list, count);
    if (main) fstats::g_m2pass = false;
}
const uintptr_t k_passDetours[2] = {(uintptr_t)&passDetour<0>, (uintptr_t)&passDetour<1>};

// --- IDirect3DDevice9 detours ----------------------------------------------------------

typedef long HR;
enum VtIndex {
    VT_SET_TRANSFORM = 44, VT_SET_MATERIAL = 49, VT_SET_LIGHT = 51, VT_LIGHT_ENABLE = 53,
    VT_SET_RS = 57, VT_SET_TEXTURE = 65, VT_SET_TSS = 67, VT_SET_SS = 69,
    VT_DRAW_P = 81, VT_DRAW_IP = 82, VT_DRAW_P_UP = 83, VT_DRAW_IP_UP = 84,
    VT_SET_DECL = 87, VT_SET_FVF = 89, VT_SET_VS = 92, VT_SET_VSCF = 94,
    VT_SET_STREAM = 100, VT_SET_INDICES = 104, VT_SET_PS = 107, VT_SET_PSCF = 109,
};

// Shadow of the device state as set through the vtable (valid once set after install).
struct Shadow {
    uint32_t rs[256];
    uint8_t rsOk[256];
    uint32_t ss[16][16];
    uint8_t ssOk[16][16];
    uint32_t tss[8][33];
    uint8_t tssOk[8][33];
    uint32_t tex[16];
    uint8_t texOk[16];
    float xf[25][16];
    uint8_t xfOk[25];
    uint8_t mat[68];
    uint8_t matOk;
    uint8_t light[8][104];
    uint8_t lightOk[8];
    uint32_t lightOn[8];
    uint8_t lightOnOk[8];
    uint32_t vs, ps, decl, fvf, ib;
    uint8_t vsOk, psOk, declOk, fvfOk, ibOk;
    uint32_t stream[4][3];
    uint8_t streamOk[4];
    float vsc[256][4];
    uint8_t vscOk[256];
    float psc[32][4];
    uint8_t pscOk[32];
} g_sh;

inline bool measuring() { return fstats::g_m2pass && fstats::g_counting; }
// Compares and stores one value; true when it was already the value in place.
template <class T> inline bool same(T &slot, uint8_t &ok, T v) {
    bool r = ok && slot == v;
    slot = v;
    ok = 1;
    return r;
}
inline bool sameMem(void *slot, uint8_t &ok, const void *v, size_t n) {
    if (!v) return false;
    bool r = ok && memcmp(slot, v, n) == 0;
    memcpy(slot, v, n);
    ok = 1;
    return r;
}

void *o_vt[120];
#define ORIG(idx, T) ((T)o_vt[idx])

// Times the client's call when in the M2 pass; `red` = redundant (counted in bytes).
#define TIMED(counter, red, call)                                                                                  \
    do {                                                                                                           \
        if (!measuring()) return call;                                                                             \
        const int64_t t0 = timing::now();                                                                          \
        HR r = call;                                                                                               \
        fstats::add(counter, 1, (red) ? 1 : 0, t0);                                                                \
        return r;                                                                                                  \
    } while (0)

HR __stdcall dSetRS(void *d, uint32_t st, uint32_t v) {
    bool red = st < 256 && same(g_sh.rs[st], g_sh.rsOk[st], v);
    TIMED(fstats::D3D_STATE, red, ORIG(VT_SET_RS, HR(__stdcall *)(void *, uint32_t, uint32_t))(d, st, v));
}
HR __stdcall dSetSS(void *d, uint32_t s, uint32_t t, uint32_t v) {
    bool red = s < 16 && t < 16 && same(g_sh.ss[s][t], g_sh.ssOk[s][t], v);
    TIMED(fstats::D3D_STATE, red, ORIG(VT_SET_SS, HR(__stdcall *)(void *, uint32_t, uint32_t, uint32_t))(d, s, t, v));
}
HR __stdcall dSetTSS(void *d, uint32_t s, uint32_t t, uint32_t v) {
    bool red = s < 8 && t < 33 && same(g_sh.tss[s][t], g_sh.tssOk[s][t], v);
    TIMED(fstats::D3D_STATE, red,
          ORIG(VT_SET_TSS, HR(__stdcall *)(void *, uint32_t, uint32_t, uint32_t))(d, s, t, v));
}
HR __stdcall dSetTexture(void *d, uint32_t s, void *tex) {
    bool red = s < 16 && same(g_sh.tex[s], g_sh.texOk[s], (uint32_t)(uintptr_t)tex);
    TIMED(fstats::D3D_TEXTURE, red, ORIG(VT_SET_TEXTURE, HR(__stdcall *)(void *, uint32_t, void *))(d, s, tex));
}
HR __stdcall dSetTransform(void *d, uint32_t st, const float *m) {
    int k = st < 24 ? (int)st : st == 256 ? 24 : -1;
    bool red = k >= 0 && sameMem(g_sh.xf[k], g_sh.xfOk[k], m, 64);
    TIMED(fstats::D3D_XFORM, red, ORIG(VT_SET_TRANSFORM, HR(__stdcall *)(void *, uint32_t, const float *))(d, st, m));
}
HR __stdcall dSetMaterial(void *d, const void *m) {
    bool red = sameMem(g_sh.mat, g_sh.matOk, m, 68);
    TIMED(fstats::D3D_XFORM, red, ORIG(VT_SET_MATERIAL, HR(__stdcall *)(void *, const void *))(d, m));
}
HR __stdcall dSetLight(void *d, uint32_t i, const void *l) {
    bool red = i < 8 && sameMem(g_sh.light[i], g_sh.lightOk[i], l, 104);
    TIMED(fstats::D3D_XFORM, red, ORIG(VT_SET_LIGHT, HR(__stdcall *)(void *, uint32_t, const void *))(d, i, l));
}
HR __stdcall dLightEnable(void *d, uint32_t i, uint32_t on) {
    bool red = i < 8 && same(g_sh.lightOn[i], g_sh.lightOnOk[i], on);
    TIMED(fstats::D3D_XFORM, red, ORIG(VT_LIGHT_ENABLE, HR(__stdcall *)(void *, uint32_t, uint32_t))(d, i, on));
}
HR __stdcall dSetDecl(void *d, void *v) {
    bool red = same(g_sh.decl, g_sh.declOk, (uint32_t)(uintptr_t)v);
    TIMED(fstats::D3D_SHADER, red, ORIG(VT_SET_DECL, HR(__stdcall *)(void *, void *))(d, v));
}
HR __stdcall dSetFVF(void *d, uint32_t f) {
    bool red = same(g_sh.fvf, g_sh.fvfOk, f);
    TIMED(fstats::D3D_SHADER, red, ORIG(VT_SET_FVF, HR(__stdcall *)(void *, uint32_t))(d, f));
}
HR __stdcall dSetVS(void *d, void *v) {
    bool red = same(g_sh.vs, g_sh.vsOk, (uint32_t)(uintptr_t)v);
    TIMED(fstats::D3D_SHADER, red, ORIG(VT_SET_VS, HR(__stdcall *)(void *, void *))(d, v));
}
HR __stdcall dSetPS(void *d, void *v) {
    bool red = same(g_sh.ps, g_sh.psOk, (uint32_t)(uintptr_t)v);
    TIMED(fstats::D3D_SHADER, red, ORIG(VT_SET_PS, HR(__stdcall *)(void *, void *))(d, v));
}
HR __stdcall dSetStream(void *d, uint32_t s, void *vb, uint32_t off, uint32_t stride) {
    bool red = false;
    if (s < 4) {
        red = g_sh.streamOk[s] && g_sh.stream[s][0] == (uint32_t)(uintptr_t)vb && g_sh.stream[s][1] == off &&
              g_sh.stream[s][2] == stride;
        g_sh.stream[s][0] = (uint32_t)(uintptr_t)vb, g_sh.stream[s][1] = off, g_sh.stream[s][2] = stride;
        g_sh.streamOk[s] = 1;
    }
    TIMED(fstats::D3D_STREAM, red,
          ORIG(VT_SET_STREAM, HR(__stdcall *)(void *, uint32_t, void *, uint32_t, uint32_t))(d, s, vb, off, stride));
}
HR __stdcall dSetIndices(void *d, void *ib) {
    bool red = same(g_sh.ib, g_sh.ibOk, (uint32_t)(uintptr_t)ib);
    TIMED(fstats::D3D_STREAM, red, ORIG(VT_SET_INDICES, HR(__stdcall *)(void *, void *))(d, ib));
}
// Constants: per float4 register; a call is redundant when every register it sends is unchanged.
uint32_t constRegs(float (*sh)[4], uint8_t *ok, uint32_t max, uint32_t start, const float *v, uint32_t n,
                   uint32_t *same) {
    *same = 0;
    if (!v) return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t r = start + i;
        if (r >= max) break;
        if (ok[r] && memcmp(sh[r], v + i * 4, 16) == 0) (*same)++;
        memcpy(sh[r], v + i * 4, 16);
        ok[r] = 1;
    }
    return n;
}
HR __stdcall dSetVSCF(void *d, uint32_t start, const float *v, uint32_t n) {
    uint32_t sameRegs;
    uint32_t regs = constRegs(g_sh.vsc, g_sh.vscOk, 256, start, v, n, &sameRegs);
    if (measuring()) fstats::add(fstats::D3D_VS_REGS, regs, sameRegs);
    TIMED(fstats::D3D_VS_CONST, regs && sameRegs == regs,
          ORIG(VT_SET_VSCF, HR(__stdcall *)(void *, uint32_t, const float *, uint32_t))(d, start, v, n));
}
HR __stdcall dSetPSCF(void *d, uint32_t start, const float *v, uint32_t n) {
    uint32_t sameRegs;
    uint32_t regs = constRegs(g_sh.psc, g_sh.pscOk, 32, start, v, n, &sameRegs);
    TIMED(fstats::D3D_PS_CONST, regs && sameRegs == regs,
          ORIG(VT_SET_PSCF, HR(__stdcall *)(void *, uint32_t, const float *, uint32_t))(d, start, v, n));
}
inline void frameDraw(uint32_t prims) {
    if (fstats::g_counting) fstats::add(fstats::D3D_FRAME_DRAWS, 1, prims);
}
#define DRAWN(prims, call)                                                                                         \
    do {                                                                                                           \
        frameDraw(prims);                                                                                          \
        if (!measuring()) return call;                                                                             \
        const int64_t t0 = timing::now();                                                                          \
        HR r = call;                                                                                               \
        fstats::add(fstats::D3D_DRAW, 1, prims, t0);                                                               \
        return r;                                                                                                  \
    } while (0)
HR __stdcall dDrawIP(void *d, uint32_t type, int32_t base, uint32_t minIdx, uint32_t nv, uint32_t start,
                     uint32_t prims) {
    DRAWN(prims, ORIG(VT_DRAW_IP, HR(__stdcall *)(void *, uint32_t, int32_t, uint32_t, uint32_t, uint32_t,
                                                   uint32_t))(d, type, base, minIdx, nv, start, prims));
}
HR __stdcall dDrawP(void *d, uint32_t type, uint32_t start, uint32_t prims) {
    DRAWN(prims, ORIG(VT_DRAW_P, HR(__stdcall *)(void *, uint32_t, uint32_t, uint32_t))(d, type, start, prims));
}
HR __stdcall dDrawPUP(void *d, uint32_t type, uint32_t prims, const void *v, uint32_t stride) {
    DRAWN(prims, ORIG(VT_DRAW_P_UP, HR(__stdcall *)(void *, uint32_t, uint32_t, const void *, uint32_t))(
                     d, type, prims, v, stride));
}
HR __stdcall dDrawIPUP(void *d, uint32_t type, uint32_t minV, uint32_t nv, uint32_t prims, const void *idx,
                       uint32_t fmt, const void *v, uint32_t stride) {
    DRAWN(prims, ORIG(VT_DRAW_IP_UP, HR(__stdcall *)(void *, uint32_t, uint32_t, uint32_t, uint32_t, const void *,
                                                      uint32_t, const void *, uint32_t))(d, type, minV, nv, prims,
                                                                                          idx, fmt, v, stride));
}

struct VtHook {
    int idx;
    void *detour;
};
const VtHook k_vt[] = {
    {VT_SET_TRANSFORM, (void *)&dSetTransform}, {VT_SET_MATERIAL, (void *)&dSetMaterial},
    {VT_SET_LIGHT, (void *)&dSetLight},         {VT_LIGHT_ENABLE, (void *)&dLightEnable},
    {VT_SET_RS, (void *)&dSetRS},               {VT_SET_TEXTURE, (void *)&dSetTexture},
    {VT_SET_TSS, (void *)&dSetTSS},             {VT_SET_SS, (void *)&dSetSS},
    {VT_DRAW_P, (void *)&dDrawP},               {VT_DRAW_IP, (void *)&dDrawIP},
    {VT_DRAW_P_UP, (void *)&dDrawPUP},          {VT_DRAW_IP_UP, (void *)&dDrawIPUP},
    {VT_SET_DECL, (void *)&dSetDecl},           {VT_SET_FVF, (void *)&dSetFVF},
    {VT_SET_VS, (void *)&dSetVS},               {VT_SET_VSCF, (void *)&dSetVSCF},
    {VT_SET_STREAM, (void *)&dSetStream},       {VT_SET_INDICES, (void *)&dSetIndices},
    {VT_SET_PS, (void *)&dSetPS},               {VT_SET_PSCF, (void *)&dSetPSCF},
};

void **g_vtbl; // the hooked vtable (DXVK's D3D9DeviceEx), null when not hooked
int g_vtHooked;

void **deviceVtbl() {
    uint32_t gx = *(const uint32_t *)GX_DEVICE_PTR;
    if (!wow::isValidPtr(gx)) return nullptr;
    uint32_t gxv = at<uint32_t>(gx, 0);
    if (!wow::isValidPtr(gxv) || at<uint32_t>(gxv, 0x68) != GX_PRESENT_D3D) return nullptr; // not the D3D device
    uint32_t dev = at<uint32_t>(gx, GX_D3D_DEVICE);
    if (!wow::isValidPtr(dev)) return nullptr;
    uint32_t vt = at<uint32_t>(dev, 0);
    return wow::isValidPtr(vt) ? (void **)(uintptr_t)vt : nullptr;
}

bool hookVtbl() {
    void **vt = deviceVtbl();
    if (!vt) {
        LOG("m2draw: no Direct3D 9 device found; D3D counters off");
        return false;
    }
    memset(&g_sh, 0, sizeof g_sh); // nothing known about the device state yet
    g_vtHooked = 0;
    for (const VtHook &h : k_vt) {
        o_vt[h.idx] = vt[h.idx];
        if (!o_vt[h.idx]) continue;
        patch_bytes((uintptr_t)&vt[h.idx], &h.detour, sizeof h.detour);
        g_vtHooked++;
    }
    g_vtbl = vt;
    LOG("m2draw: %d IDirect3DDevice9 methods counted (vtable %08X)", g_vtHooked, (unsigned)(uintptr_t)vt);
    return true;
}

void unhookVtbl() {
    if (!g_vtbl) return;
    int kept = 0;
    for (const VtHook &h : k_vt) {
        if (!o_vt[h.idx]) continue;
        if (g_vtbl[h.idx] != h.detour) { // something hooked on top of ours: leave both
            kept++;
            continue;
        }
        patch_bytes((uintptr_t)&g_vtbl[h.idx], &o_vt[h.idx], sizeof(void *));
    }
    if (kept) LOG("m2draw: %d vtable entries changed by something else since; left as they are", kept);
    g_vtbl = nullptr;
    g_vtHooked = 0;
}

// --- Install / remove --------------------------------------------------------------------

bool g_passOn, g_passRefused;
uint32_t g_frames;

// o_pass keeps the target after a switch off: a detour still running returns through it.
bool g_passSet[2];
bool setPassSites(bool on) {
    for (int i = 0; i < 2; i++) {
        const uintptr_t site = k_passSites[i];
        if (!on && !g_passSet[i]) continue;
        if (!on && callsite::check((const uint8_t *)site, site, ADDR_PASS, k_passDetours[i]) != callsite::OURS) {
            LOG("m2draw: call at 0x%06X was redirected again by something else; left as it is", (unsigned)site);
            return false;
        }
        callsite::Result r =
            callsite::set((uint8_t *)site, site, on, ADDR_PASS, k_passDetours[i], (uintptr_t *)&o_pass[i], write_code);
        if (on && r == callsite::NOT_A_CALL) {
            LOG("m2draw: call site 0x%06X is not the expected call; M2 pass flag off", (unsigned)site);
            if (i == 1) setPassSites(false);
            return false;
        }
        if (on && r == callsite::CHAINED)
            LOG("m2draw: call at 0x%06X already pointed elsewhere (another DLL); chained", (unsigned)site);
        g_passSet[i] = on;
    }
    return true;
}

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    lua::setField(L, 1, "measuring", g_passOn ? 1 : 0);
    lua::setField(L, 1, "d3dMethods", g_vtHooked);
    return 1;
}

} // namespace

void m2DrawOnSceneEnd() {
    if (timing::threadId() != fstats::g_main_tid) return;
    if (g_frames < 2) {
        g_frames++;
        return;
    }
    const bool want = fstats::g_counting && fstats::wrCounters() && fstats::wrM2();
    if (want && !g_passOn && !g_passRefused) {
        if (setPassSites(true)) {
            g_passOn = true;
            hookVtbl();
            LOG("m2draw: measuring on (M2 pass flag, gauges%s)", g_vtbl ? ", D3D calls" : "");
        } else {
            g_passRefused = true;
        }
    } else if (!want && g_passOn) {
        unhookVtbl();
        if (setPassSites(false)) {
            g_passOn = false;
            LOG("m2draw: measuring off");
        } else {
            g_passRefused = true; // the detours stay and only set the flag
            g_passOn = false;
        }
    }
}

void registerM2DrawLua() { lua::registerFunction("DucielPerf_GetM2DrawStats", &luaStats); }

} // namespace perf
