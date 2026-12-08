// Map chunk pass savings for a long far clip (0.9.23, settings wmosort and
// chunkthrottle; 0.9.65, chunkcull; all default off). The rules are in
// mapchunks_core.h and chunkcull_core.h; why and the measurements in
// docs/far-clip.md.
//
//   0x6984F0  wmPass3: walk the ADT areas around the camera  __thiscall(this)
//             (only caller 0x6983E4, once per world update)
//   0x6C1F70  walk one area's map chunks                     __thiscall(area, int update)
//             (only caller 0x6985B7, inside 0x6984F0; ret 4)
//   0x6AFAD0  per map chunk update                           __thiscall(chunk)
//             (only caller 0x6C1FDF, the chunk loop 0x6C1F70)
//   0x6816F0  move a WMO into its depth bucket               __thiscall(wmo)
//             (only caller 0x6AFCE7, inside 0x6AFAD0)
// Chunk: box min +0x44 (x, y, z), max +0x50; grid index +0x8C / +0x90; WMO
// references: list +0xE4, link offset +0xDC, WMO = [ref + 4].
// Area: grid index +0x88 (= chunk +0x8C >> 4) / +0x8C (= chunk +0x90 >> 4).
// Chunk rectangle (grid): 0xC63274 min +0x90, 0xC63278 min +0x8C, 0xC6327C
// max +0x90, 0xC63280 max +0x8C.
// Frustum: 8 corners at 0xC7BCD8 (0x5C43B0), their bounding box min 0xC7CB5C,
// max 0xC7CB68 (0x7C1450); both set by the camera update 0x680BC0, called
// only from wuMap (0x66FE6A) before the map update. Frame time: float
// [0xC62510].
//
// The detours are created when one of the settings is first switched on,
// from the second rendered frame on (as rostercoalesce: MinHook chains
// through a jump another DLL already placed). The site timers (wr_deep) on
// 0x6983E4 / 0x6C1FDF / 0x6AFCE7 call these functions, so they time the
// detours; with chunkcull, wmChunks counts the chunks visited, not updated.
// Main thread only; anything else passes straight through.
// chunkcull also builds the frustum's planes from the corners (chunkcull_core.h,
// Frustum3) and skips chunks wholly outside them; in check mode that runs dry and
// two draw call sites (0x683C3C -> 0x682F40 chunks, 0x6837AE -> 0x682EF0 objects)
// count what the game draws that the dry run would have skipped.
//
// Lua:
//   DucielPerf_GetMapChunkStats([t]) -> t
//       installed, wmosort, chunkthrottle, chunkcull, cullVerify (1/0),
//       wmoRecorded, wmoReplayed, chunksUpdated, chunksSkipped (far chunks
//       not due), chunksCaughtUp (far chunks updated on their turn);
//       chunkcull (totals since start; per frame = / cullPasses):
//       cullPasses, cullVisited, cullInView, cullLifetime, cullSkipped,
//       cullFresh, areasWalked, areasSwept, areasSkipped, wmoStamped,
//       wmoMoved, gridReady, gridBroken, cullOff (passes not culled:
//       unusable frustum or a too wide rectangle);
//       verify: verifyPasses, culledInBox, wmoChecked, wmoMissed,
//       cornerMismatch, missedMaxR; band (yards), bandChunks, bandMoves
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "callsite_core.h"
#include "chunkcull_core.h"
#include "framestats.h"
#include "mapchunks_core.h"
#include "perf.h"
#include "../core/timing.h"

namespace perf {

Switch g_sw_wmosort, g_sw_chunkthrottle, g_sw_chunkcull;

namespace {

constexpr uintptr_t ADDR_PASS = 0x6984F0;
constexpr uintptr_t ADDR_AREA = 0x6C1F70;
constexpr uintptr_t ADDR_CHUNK = 0x6AFAD0;
constexpr uintptr_t ADDR_WMO = 0x6816F0;
constexpr uintptr_t FRAME_TIME = 0xC62510;
constexpr uintptr_t FRUSTUM_BOX = 0xC7CB5C;
constexpr uintptr_t FRUSTUM_CORNERS = 0xC7BCD8;
constexpr uintptr_t CHUNK_RECT = 0xC63274;
constexpr uintptr_t DEPTH_PLANE = 0xC7CFB8; // x, y, z, d: horizontal camera direction

// The client's first instructions.
const uint8_t k_pass[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0xA1, 0x7C, 0x32, 0xC6, 0x00};
const uint8_t k_area[] = {0x55, 0x8B, 0xEC, 0x53, 0x56, 0x57, 0x8B, 0xF9, 0x8B, 0x8F, 0x74, 0x02, 0x00, 0x00};
const uint8_t k_chunk[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x34, 0xD9, 0x05, 0xB4, 0xBC, 0xC7, 0x00};
const uint8_t k_wmo[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0xD9, 0x05, 0xC0, 0xCF, 0xC7, 0x00};

typedef void(__fastcall *ThisFn)(uint32_t self);
typedef void(__fastcall *AreaFn)(uint32_t area, uint32_t edx, uint32_t update);
ThisFn o_pass, o_chunk, o_wmo;
AreaFn o_area;

constexpr uint32_t WMO_CAP = 65536; // 58,703 moves in a Stormwind frame at far clip 2200: one replay
mapchunks::WmoDefer g_defer;
mapchunks::Throttle g_throttle;

// chunkcull
chunkcull::Footprint g_fp;     // chunks with the full update
chunkcull::Footprint g_fpBand; // g_fp grown by the largest object radius: chunks whose objects are checked
chunkcull::Footprint g_fpFull; // g_fp before the depth cut (verify)
bool g_depthOn = true;         // cfg chunkcull_depth
bool g_cutPass;                // this pass has the depth cut
// The depth along the camera plane, as 0x6818B0 / 0x6816F0 compute it.
float depthOf(const float *p) {
    const float *pl = (const float *)0xC7CFB8;
    return pl[0] * p[0] + pl[1] * p[1] + pl[2] * p[2] + pl[3];
}
chunkcull::GridMap g_grid;
chunkcull::Ages g_ages;
chunkcull::ReachCache g_reach;
chunkcull::Stamp g_stamp;   // objects moved this pass (the stamp itself)
chunkcull::Stamp g_moved;   // verify: every object the pass asked to move
chunkcull::Stamp g_candSet; // verify: objects of culled chunks, deduplicated
constexpr uint32_t CAND_CAP = 16384;
uint32_t g_cand[CAND_CAP], g_nCand;
// Band: the largest object radius met so far (objects moved from chunks in
// view), at least BAND_MIN, at most BAND_MAX.
constexpr float BAND_MIN = 64, BAND_MAX = 256;
float g_maxR;
float g_band = BAND_MIN;
// 3D: the frustum's planes (from the same corners); a chunk in the footprint
// whose box is outside them gets no render work.
chunkcull::Frustum3 g_f3;
bool g_3dOn = true; // cfg / setting chunkcull_3d
bool g_3dPass;      // this pass culls in 3D (on, planes valid)
// Check mode: the 3D cull runs dry (decisions recorded, nothing skipped), and
// the draw's own frustum tests (0x683C3C chunks, 0x6837AE objects) count what
// the dry run would have skipped but the game draws.
bool g_dryPass;  // this pass is a dry run
bool g_dryDraw;  // the draw after the last pass checks against its records
bool g_noKeep;   // inside a move that is not a "keep" of the 3D rule
chunkcull::Stamp g_would3d; // chunks the dry run would cull in 3D
chunkcull::Stamp g_objSkip; // objects the 3D rule would not move (from those chunks)
chunkcull::Stamp g_objKeep; // objects moved through chunks or rules the 3D cull keeps
bool g_drawHooks;           // the three draw call sites are ours
bool g_drawFailed;          // they could not be redirected, or another DLL redirected one on top: left as they are
uintptr_t o_drawChunkTest, o_drawObjTest, o_drawRefObjTest;
// Per tile: the height range of its chunks' boxes, whether one has liquid,
// and the largest reach of its chunks' objects beyond their chunk's box,
// measured when the tile is walked (at most once per K passes); trusted for
// fewer than 2K passes (a skipped tile is swept every K).
struct TileInfo {
    uint32_t area, pass;
    float zmin, zmax, reach;
    float x0, y0, x1, y1; // the chunks' boxes, may stick out of the grid square
    bool water, valid;
};
TileInfo g_tiles[64 * 64];
TileInfo &tileOf(const uint32_t *a) { return g_tiles[((a[1] & 63) << 6) | (a[0] & 63)]; }
bool g_tileRefresh;  // this walk measures the tile
float g_accZmin, g_accZmax, g_accReach;
float g_accX0, g_accY0, g_accX1, g_accY1;
bool g_accWater;
float g_curBand;     // the walked tile's object reach (else the global band): chunks within it have their objects checked
bool g_tileWould;    // dry run: this tile is walked although the 3D cull would skip it
bool g_cullPass;   // this pass culls (chunkcull on, frustum usable)
bool g_verifyPass; // this pass also checks
bool g_areaSweep;  // inside an area walked for its lifetime turn only
uint32_t g_areaIdx[2];
bool g_inArea;
bool g_stampOn = true, g_verifyOn;
int g_gridLogged; // 1: "learned" logged, 2: "not usable" logged
struct CullStats {
    uint64_t passes, visited, inView, lifetime, skipped, areasWalked, areasSwept, areasSkipped, wmoStamped,
        wmoMoved, off, verifyPasses, culledInBox, wmoChecked, wmoMissed, cornerMismatch, bandChunks, bandMoves,
        cutOff, depthCut, chunkMissed, bandCached, cull3d, f3Invalid, dryPasses, drawChunks, drawObjects,
        chunk3dMissed, obj3dMissed, water3d, tiles3d, reachWalks, frustumChecked, frustumMissed, keptChecked,
        keptInside;
    float missedMaxR; // verify: largest radius among the objects missed
} g_cs;

DWORD g_tid;        // main thread (first SceneEnd)
uint32_t g_frames;  // SceneEnds seen, capped
bool g_want;        // a setting is on, detours not created yet (waiting for frame 2)
bool g_wantWmo, g_wantThrottle, g_wantCull;
bool g_failed;      // creating the detours failed: all stay off
bool g_inPass;      // inside 0x6984F0 on the main thread

inline bool mainThread() { return timing::threadId() == g_tid; }
void moveNow(uint32_t wmo) { o_wmo(wmo); }

template <class T> inline T rd(uint32_t addr) { return *(const T *)(uintptr_t)addr; }

void __fastcall wmoDetour(uint32_t wmo) {
    if (g_inPass && mainThread()) {
        if (g_verifyPass) g_moved.seen(wmo);
        if (g_dryPass && !g_noKeep) g_objKeep.seen(wmo); // moved through a chunk the 3D rule keeps
        if (g_cullPass && g_stampOn) {
            if (g_stamp.seen(wmo)) {
                g_cs.wmoStamped++;
                return;
            }
            g_cs.wmoMoved++;
        }
        if (g_cullPass) {
            float r = rd<float>(wmo + 0x68);
            if (r < 0) r = -r;
            if (r > g_maxR && r < 100000.0f) g_maxR = r;
        }
        if (g_sw_wmosort.on && g_defer.record(wmo, &moveNow)) return;
    }
    o_wmo(wmo);
}

// The client's own test at 0x6AFC1B: the chunk's 3D box meets the frustum box.
bool inFrustumBox(const float *c, const float *f) {
    return c[0] <= f[3] && c[1] <= f[4] && c[2] <= f[5] && c[3] >= f[0] && c[4] >= f[1] && c[5] >= f[2];
}

// verify: the WMOs a culled chunk would have moved (the client's loop at
// 0x6AFCAB, read only), kept for the end of the pass.
void collectWmos(uint32_t chunk) {
    uint32_t ref = rd<uint32_t>(chunk + 0xE4);
    uint32_t link = rd<uint32_t>(chunk + 0xDC);
    for (int guard = 0; !(ref & 1) && ref && guard < 4096; guard++) {
        uint32_t wmo = rd<uint32_t>(ref + 4);
        if ((rd<uint8_t>(wmo + 0xC) & 0x80) && (rd<uint32_t>(wmo + 0x88) || rd<uint32_t>(wmo + 0x174)) &&
            !g_candSet.seen(wmo) && g_nCand < CAND_CAP)
            g_cand[g_nCand++] = wmo;
        ref = rd<uint32_t>(link + ref + 4);
    }
}

// verify, end of pass: an object of a culled chunk that nothing moved,
// although its bounding sphere (+0x5C centre, +0x68 radius: what 0x6816F0
// and the draw's sphere test 0x683700 read) reaches the frustum's ground
// polygon (uncut, no margin) and the client would give it a bucket (depth -
// radius, as 0x6816F0), would be missing from its bucket.
void checkWmos() {
    for (uint32_t i = 0; i < g_nCand; i++) {
        uint32_t wmo = g_cand[i];
        g_cs.wmoChecked++;
        if (g_moved.has(wmo)) continue;
        float x = rd<float>(wmo + 0x5C), y = rd<float>(wmo + 0x60), r = rd<float>(wmo + 0x68);
        if (r < 0) r = -r;
        if (!g_fpFull.touchesDisc(x, y, r, -g_fpFull.margin)) continue;
        const float c[3] = {x, y, rd<float>(wmo + 0x64)};
        if (chunkcull::clientBucket(depthOf(c) - rd<float>(wmo + 0x68)) >= 32) continue;
        if (r > g_cs.missedMaxR) g_cs.missedMaxR = r;
        if (g_cs.wmoMissed++ < 8)
            LOG("chunkcull verify: object %08X (%.0f, %.0f, r %.0f) reaches the view but nothing moved it (band %.0f)",
                (unsigned)wmo, x, y, r, g_band);
    }
    g_nCand = 0;
}

// A chunk whose own update is skipped but whose objects may reach the view
// (just outside the footprint: the band; or in the footprint but outside the
// 3D frustum): its objects whose sphere reaches the footprint (and the 3D
// frustum) go to their bucket, as the client would have done through this
// chunk (step 6 of 0x6AFAD0). The draw culls them again. Returns the largest
// reach of the chunk's objects beyond its box (all of them, moved or not),
// for the reach cache.
//
// Dry run (check mode): the 3D decision is only recorded. Objects moved are
// those the 2D rule moves (as without the 3D cull); those the 3D rule would
// skip go into g_objSkip, those it keeps into g_objKeep.
float walkObjects(uint32_t chunk, const float *lo, const float *hi) {
    g_cs.bandChunks++;
    float maxReach = 0;
    uint32_t ref = rd<uint32_t>(chunk + 0xE4);
    uint32_t link = rd<uint32_t>(chunk + 0xDC);
    for (int guard = 0; !(ref & 1) && ref && guard < 4096; guard++) {
        uint32_t obj = rd<uint32_t>(ref + 4);
        ref = rd<uint32_t>(link + ref + 4);
        const float c[3] = {rd<float>(obj + 0x5C), rd<float>(obj + 0x60), rd<float>(obj + 0x64)};
        float r = rd<float>(obj + 0x68);
        if (r < 0) r = -r;
        float reach = chunkcull::objectReach(c, r, lo, hi);
        if (reach > maxReach && reach < 100000.0f) maxReach = reach;
        if (!(rd<uint8_t>(obj + 0xC) & 0x80) || !(rd<uint32_t>(obj + 0x88) || rd<uint32_t>(obj + 0x174))) continue;
        bool vis2 = g_fp.touchesDisc(c[0], c[1], r);
        bool vis3 = !(g_3dPass && g_f3.sphereOutside(c, r, chunkcull::MARGIN3));
        if (g_dryPass) {
            // In a tile the 3D cull would skip, nothing of it would be moved.
            if (vis2 && vis3 && !g_tileWould) g_objKeep.seen(obj); // the real rule moves it
            else g_objSkip.seen(obj);                               // the real rule would not
            if (!vis2 || (g_stampOn && g_stamp.has(obj))) continue;
            g_cs.bandMoves++;
            bool prev = g_noKeep;
            g_noKeep = true; // moved by the 2D rule: not a "keep" of the 3D rule
            wmoDetour(obj);
            g_noKeep = prev;
            continue;
        }
        if (!vis2 || !vis3 || (g_stampOn && g_stamp.has(obj))) continue;
        g_cs.bandMoves++;
        wmoDetour(obj);
    }
    if (maxReach > g_maxR) g_maxR = maxReach;
    return maxReach;
}

// The largest reach of the chunk's objects beyond its box (all of them), read
// only: for measuring a tile.
float reachOf(uint32_t chunk, const float *lo, const float *hi) {
    g_cs.reachWalks++;
    float maxReach = 0;
    uint32_t ref = rd<uint32_t>(chunk + 0xE4);
    uint32_t link = rd<uint32_t>(chunk + 0xDC);
    for (int guard = 0; !(ref & 1) && ref && guard < 4096; guard++) {
        uint32_t obj = rd<uint32_t>(ref + 4);
        ref = rd<uint32_t>(link + ref + 4);
        const float c[3] = {rd<float>(obj + 0x5C), rd<float>(obj + 0x60), rd<float>(obj + 0x64)};
        float reach = chunkcull::objectReach(c, rd<float>(obj + 0x68), lo, hi);
        if (reach > maxReach && reach < 100000.0f) maxReach = reach;
    }
    if (maxReach > g_maxR) g_maxR = maxReach;
    return maxReach;
}

// The chunk's 3D box: the union of +0x44..+0x50 (what 0x6AFAD0 tests) and
// +0x94..+0xA8 (what the chunk draw 0x683BF0 tests through 0x682F40), when the
// latter is a valid box.
void chunkBox3(uint32_t chunk, const float *box44, float *lo, float *hi) {
    float b[6];
    memcpy(b, (const void *)(uintptr_t)(chunk + 0x94), sizeof b);
    bool ok = true;
    for (int k = 0; k < 3; k++)
        if (!chunkcull::finite(b[k]) || !chunkcull::finite(b[3 + k]) || b[k] > b[3 + k]) ok = false;
    for (int k = 0; k < 3; k++) {
        lo[k] = box44[k];
        hi[k] = box44[3 + k];
        if (ok && b[k] < lo[k]) lo[k] = b[k];
        if (ok && b[3 + k] > hi[k]) hi[k] = b[3 + k];
    }
    // Its liquid layers (+0x118..+0x124): the box 0x68DF40 gives a layer (used
    // at 0x6AFD38 for its bucket) is the chunk's +0x44 box with z from
    // [layer + 4] to [layer + 8].
    for (int i = 0; i < 4; i++) {
        uint32_t layer = rd<uint32_t>(chunk + 0x118 + 4 * i);
        if (!layer) continue;
        float z0 = rd<float>(layer + 4), z1 = rd<float>(layer + 8);
        if (!chunkcull::finite(z0) || !chunkcull::finite(z1)) {
            lo[2] = -chunkcull::BIG; // unreadable: never culled in 3D
            hi[2] = chunkcull::BIG;
            continue;
        }
        if (z0 < lo[2]) lo[2] = z0;
        if (z1 > hi[2]) hi[2] = z1;
    }
}

// Objects of a chunk not updated for drawing, through the reach cache: walked
// unless the last walk (under K passes old) showed none of them can reach the
// footprint and the 3D frustum from this box.
void objectsOf(uint32_t chunk, const uint32_t *g, const float *lo, const float *hi) {
    chunkcull::ReachCache::Slot &rs = g_reach.slot(g[0], g[1]);
    if (!g_dryPass && chunkcull::ReachCache::fresh(rs, chunk, g_ages.pass)) {
        float e = rs.reach;
        const float glo[3] = {lo[0] - e, lo[1] - e, lo[2] - e}, ghi[3] = {hi[0] + e, hi[1] + e, hi[2] + e};
        if (!g_fp.touches(lo[0], lo[1], hi[0], hi[1], e) ||
            (g_3dPass && g_f3.boxOutside(glo, ghi, chunkcull::MARGIN3))) {
            g_cs.bandCached++;
            return;
        }
    }
    rs.reach = walkObjects(chunk, lo, hi);
    rs.chunk = chunk;
    rs.pass = g_ages.pass;
}

// Dry run, chunk check at the end of the frame: the boxes a chunk is drawn
// by (+0x44, +0x94, and its liquid's: the +0x44 box with the layers' heights),
// for chunks the 3D cull would skip, and a sample of those it keeps (to see
// that the frustum read at the end of the frame is a real one).
struct DryBoxes {
    float b[3][6];
    int n;
};
constexpr uint32_t DRY_CAP = 16384, KEPT_CAP = 2048;
DryBoxes g_dryBoxes[DRY_CAP], g_keptBoxes[KEPT_CAP];
uint32_t g_nDry, g_nKept;

void boxesOf(uint32_t chunk, DryBoxes &d) {
    d.n = 0;
    memcpy(d.b[d.n++], (const void *)(uintptr_t)(chunk + 0x44), 24);
    memcpy(d.b[d.n], (const void *)(uintptr_t)(chunk + 0x94), 24);
    bool ok = true;
    for (int k = 0; k < 3; k++)
        if (!chunkcull::finite(d.b[d.n][k]) || !chunkcull::finite(d.b[d.n][3 + k]) || d.b[d.n][k] > d.b[d.n][3 + k])
            ok = false;
    if (ok) d.n++;
    float z0 = chunkcull::BIG, z1 = -chunkcull::BIG;
    for (int i = 0; i < 4; i++) {
        uint32_t layer = rd<uint32_t>(chunk + 0x118 + 4 * i);
        if (!layer) continue;
        if (rd<float>(layer + 4) < z0) z0 = rd<float>(layer + 4);
        if (rd<float>(layer + 8) > z1) z1 = rd<float>(layer + 8);
    }
    if (z0 <= z1) {
        memcpy(d.b[d.n], d.b[0], 24);
        d.b[d.n][2] = z0;
        d.b[d.n][5] = z1;
        d.n++;
    }
}
void recordDry(uint32_t chunk) {
    if (g_nDry < DRY_CAP) boxesOf(chunk, g_dryBoxes[g_nDry++]);
}
void recordKept(uint32_t chunk) {
    if (g_nKept < KEPT_CAP) boxesOf(chunk, g_keptBoxes[g_nKept++]);
}

// End of a dry-run frame: each recorded box against the game's own main-view
// frustum (0xC7D308, 6 planes) with the game's own box test (0x686940:
// 3 = inside all planes, 0 = outside one), as the chunk draws use it.
bool inGameFrustum(const DryBoxes &d) {
    typedef int(__fastcall * BoxTest)(uint32_t planes, uint32_t edx, const float *box);
    BoxTest test = (BoxTest)0x686940;
    for (int i = 0; i < d.n; i++)
        if (test(0xC7D308, 0, d.b[i]) != 0) return true;
    return false;
}
void checkDryChunks() {
    for (uint32_t i = 0; i < g_nDry; i++) {
        g_cs.frustumChecked++;
        if (inGameFrustum(g_dryBoxes[i]) && g_cs.frustumMissed++ < 8)
            LOG("chunkcull verify: a chunk the 3D cull would skip is inside the game's frustum (box %.0f %.0f %.0f / "
                "%.0f %.0f %.0f)",
                g_dryBoxes[i].b[0][0], g_dryBoxes[i].b[0][1], g_dryBoxes[i].b[0][2], g_dryBoxes[i].b[0][3],
                g_dryBoxes[i].b[0][4], g_dryBoxes[i].b[0][5]);
    }
    for (uint32_t i = 0; i < g_nKept; i++) {
        g_cs.keptChecked++;
        if (inGameFrustum(g_keptBoxes[i])) g_cs.keptInside++;
    }
    g_nDry = g_nKept = 0;
}

// Dry run, a tile the 3D cull would skip: the chunk and all its objects are
// recorded as skipped, and nothing moved for it counts as kept.
void recordTileWould(uint32_t chunk) {
    g_would3d.seen(chunk);
    recordDry(chunk);
    uint32_t ref = rd<uint32_t>(chunk + 0xE4);
    uint32_t link = rd<uint32_t>(chunk + 0xDC);
    for (int guard = 0; !(ref & 1) && ref && guard < 4096; guard++) {
        g_objSkip.seen(rd<uint32_t>(ref + 4));
        ref = rd<uint32_t>(link + ref + 4);
    }
}

void cullChunkInner(uint32_t chunk);

void cullChunk(uint32_t chunk) {
    if (!g_tileWould) {
        cullChunkInner(chunk);
        return;
    }
    recordTileWould(chunk);
    bool prev = g_noKeep;
    g_noKeep = true;
    cullChunkInner(chunk);
    g_noKeep = prev;
}

void cullChunkInner(uint32_t chunk) {
    g_cs.visited++;
    float box[6];
    memcpy(box, (const void *)(uintptr_t)(chunk + 0x44), sizeof box);
    uint32_t g[2] = {rd<uint32_t>(chunk + 0x8C), rd<uint32_t>(chunk + 0x90)};
    // Learn / check the grid layout (once learned: one chunk in 8), and that
    // the chunk belongs to its area (every chunk).
    if (!g_grid.broken) {
        float lo[2] = {box[0], box[1]}, hi[2] = {box[3], box[4]};
        if (g_inArea && ((g[0] >> 4) != g_areaIdx[0] || (g[1] >> 4) != g_areaIdx[1])) g_grid.broken = true;
        else if (!g_grid.ready || (g_cs.visited & 7) == 0) g_grid.sample(g, lo, hi);
        if (g_grid.ready && !g_gridLogged) {
            g_gridLogged = 1;
            LOG("chunkcull: grid learned (x = %.1f %+.0f * 33.33 * idx%d, y = %.1f %+.0f * 33.33 * idx%d); "
                "areas out of view are skipped",
                g_grid.offu[0], g_grid.su[0], g_grid.ku[0], g_grid.offu[1], g_grid.su[1], g_grid.ku[1]);
        } else if (g_grid.broken && g_gridLogged != 2) {
            g_gridLogged = 2;
            LOG("chunkcull: chunk boxes do not follow the grid (or one contradicts it); areas are always walked from "
                "now on (chunks are still culled)");
        }
    }
    chunkcull::Ages::Slot &s = g_ages.slot(g[0], g[1]);
    float *dt = (float *)FRAME_TIME;
    float lo[3], hi[3];
    chunkBox3(chunk, box, lo, hi);
    // Liquid layers (+0x118..+0x124): their heights are part of the 3D box
    // (chunkBox3); this only counts them and flags the tile.
    auto hasWater = [&]() {
        return rd<uint32_t>(chunk + 0x118) || rd<uint32_t>(chunk + 0x11C) || rd<uint32_t>(chunk + 0x120) ||
               rd<uint32_t>(chunk + 0x124);
    };
    if (g_tileRefresh) { // measuring the tile: height range, liquid, object reach
        if (lo[2] < g_accZmin) g_accZmin = lo[2];
        if (hi[2] > g_accZmax) g_accZmax = hi[2];
        if (lo[0] < g_accX0) g_accX0 = lo[0];
        if (lo[1] < g_accY0) g_accY0 = lo[1];
        if (hi[0] > g_accX1) g_accX1 = hi[0];
        if (hi[1] > g_accY1) g_accY1 = hi[1];
        if (!g_accWater && hasWater()) g_accWater = true;
        chunkcull::ReachCache::Slot &rs = g_reach.slot(g[0], g[1]);
        if (!chunkcull::ReachCache::fresh(rs, chunk, g_ages.pass)) {
            rs.reach = reachOf(chunk, lo, hi);
            rs.chunk = chunk;
            rs.pass = g_ages.pass;
        }
        if (rs.reach > g_accReach) g_accReach = rs.reach;
    }
    if (g_fp.touches(box[0], box[1], box[3], box[4])) {
        bool water = hasWater();
        if (water) g_cs.water3d++;
        bool out3 = g_3dPass && g_f3.boxOutside(lo, hi, chunkcull::MARGIN3);
        if (!out3 || g_dryPass) {
            g_cs.inView++;
            bool prev = g_noKeep;
            if (g_dryPass && !out3 && !g_tileWould && (g_cs.inView & 3) == 0) recordKept(chunk);
            if (out3) { // dry run: would be culled in 3D; updated anyway, recorded
                g_cs.cull3d++;
                g_would3d.seen(chunk);
                if (!g_tileWould) recordDry(chunk);
                walkObjects(chunk, lo, hi); // records the 3D rule's object decisions
                g_noKeep = true;            // the client's own moves for this chunk are not "kept"
            }
            float saved = *dt;
            *dt = g_ages.take(s, chunk);
            o_chunk(chunk);
            *dt = saved;
            g_noKeep = prev;
            return;
        }
        // In the footprint, outside the 3D frustum: no render work; its
        // objects may still reach the frustum.
        g_cs.cull3d++;
        objectsOf(chunk, g, lo, hi);
    } else if (g_fp.touches(box[0], box[1], box[3], box[4], g_curBand)) {
        objectsOf(chunk, g, lo, hi);
    }
    // The depth cut's count: in check mode, else on one pass in 16 (counted x16).
    bool sampled = g_verifyPass || (g_cs.passes & 15) == 0;
    bool cutOnly = sampled && g_cutPass && g_fpFull.touches(box[0], box[1], box[3], box[4]);
    if (cutOnly) g_cs.depthCut += g_verifyPass ? 1 : 16;
    if (g_verifyPass && inFrustumBox(box, (const float *)FRUSTUM_BOX)) {
        g_cs.culledInBox++;
        collectWmos(chunk);
        if (cutOnly) {
            // Culled by the depth cut only: the bucket the client would give it
            // (0x6AFC6C: centre +0x6C plus the chunk's offset for [0xC7F294]).
            uint32_t idx = rd<uint32_t>(0x86B580 + 4 * rd<uint32_t>(0xC7F294));
            uint32_t o = chunk + 0x83C + 12 * idx;
            float p[3] = {rd<float>(chunk + 0x6C) + rd<float>(o), rd<float>(chunk + 0x70) + rd<float>(o + 4),
                          rd<float>(chunk + 0x74) + rd<float>(o + 8)};
            int b = chunkcull::clientBucket(depthOf(p));
            if (b < 32 && g_cs.chunkMissed++ < 8)
                LOG("chunkcull verify: chunk (%u, %u) cut by depth but the client puts it in bucket %d (depth %.0f)",
                    g[0], g[1], b, depthOf(p));
        }
    }
    if (!g_areaSweep && !g_ages.due(s, chunk)) {
        g_cs.skipped++;
        return;
    }
    // Lifetime only: the frustum box emptied so nothing is bucketed.
    g_cs.lifetime++;
    float *fb = (float *)FRUSTUM_BOX;
    float savedBox[6];
    memcpy(savedBox, fb, sizeof savedBox);
    fb[0] = fb[1] = fb[2] = chunkcull::BIG;
    fb[3] = fb[4] = fb[5] = -chunkcull::BIG;
    float saved = *dt;
    *dt = g_ages.take(s, chunk);
    o_chunk(chunk);
    *dt = saved;
    memcpy(fb, savedBox, sizeof savedBox);
}

void __fastcall chunkDetour(uint32_t chunk) {
    if (!g_inPass || !mainThread()) {
        o_chunk(chunk);
        return;
    }
    if (g_cullPass) {
        cullChunk(chunk);
        return;
    }
    if (!g_sw_chunkthrottle.on) {
        o_chunk(chunk);
        return;
    }
    mapchunks::Box c, f;
    memcpy(&c, (const void *)(uintptr_t)(chunk + 0x44), sizeof c);
    memcpy(&f, (const void *)FRUSTUM_BOX, sizeof f);
    if (!mapchunks::outsideXY(c, f)) {
        g_throttle.updated++;
        o_chunk(chunk);
        return;
    }
    uint32_t cx = *(const uint32_t *)(uintptr_t)(chunk + 0x8C), cy = *(const uint32_t *)(uintptr_t)(chunk + 0x90);
    if (!g_throttle.due(cx, cy)) {
        g_throttle.skipped++;
        return;
    }
    // Its turn: age its timers by the last K frames.
    float *dt = (float *)FRAME_TIME;
    float saved = *dt;
    *dt = g_throttle.dtSum;
    o_chunk(chunk);
    *dt = saved;
    g_throttle.caughtUp++;
}


// The tile's own object reach (at least BAND_MIN), or -1 when its info is not
// usable (then the global band applies).
float tileReach(uint32_t area, const uint32_t *a) {
    const TileInfo &t = tileOf(a);
    if (!t.valid || t.area != area || g_ages.pass - t.pass >= 2 * chunkcull::K) return -1;
    return t.reach < BAND_MIN ? BAND_MIN : t.reach;
}

// Is the tile, grown by its objects' reach on every side, wholly outside the
// frustum?
bool tileOutside3d(uint32_t area, const uint32_t *a, float x0, float y0, float x1, float y1) {
    if (!g_3dPass) return false;
    const TileInfo &t = tileOf(a);
    float e = tileReach(area, a);
    if (e < 0) return false;
    const float lo[3] = {x0 - e, y0 - e, t.zmin - e}, hi[3] = {x1 + e, y1 + e, t.zmax + e};
    return g_f3.boxOutside(lo, hi, chunkcull::MARGIN3);
}

void __fastcall areaDetour(uint32_t area, uint32_t edx, uint32_t update) {
    if (!g_cullPass || !update || !g_inPass || !mainThread()) {
        o_area(area, edx, update);
        return;
    }
    uint32_t a[2] = {rd<uint32_t>(area + 0x88), rd<uint32_t>(area + 0x8C)};
    float x0, y0, x1, y1;
    bool sweep = false, would = false;
    if (g_grid.areaRect(a, &x0, &y0, &x1, &y1)) {
        float e = tileReach(area, a);
        if (e >= 0) { // the chunks' measured boxes may stick out of the grid square
            const TileInfo &t = tileOf(a);
            if (t.x0 < x0) x0 = t.x0;
            if (t.y0 < y0) y0 = t.y0;
            if (t.x1 > x1) x1 = t.x1;
            if (t.y1 > y1) y1 = t.y1;
        }
        bool out2 = e < 0 ? !g_fpBand.touches(x0, y0, x1, y1) : !g_fp.touches(x0, y0, x1, y1, e);
        bool out3 = !out2 && tileOutside3d(area, a, x0, y0, x1, y1);
        if (out3) g_cs.tiles3d++;
        if (out2 || out3) {
            if (chunkcull::areaDue(a[0], a[1], g_ages.pass)) {
                sweep = true;
                g_cs.areasSwept++;
            } else if (out3 && g_dryPass) {
                would = true; // walked, but everything in it recorded as skipped
                g_cs.areasWalked++;
            } else {
                g_cs.areasSkipped++;
                return;
            }
        } else {
            g_cs.areasWalked++;
        }
    } else {
        g_cs.areasWalked++;
    }
    TileInfo &t = tileOf(a);
    g_tileRefresh = !t.valid || t.area != area || g_ages.pass - t.pass >= chunkcull::K;
    g_accZmin = chunkcull::BIG;
    g_accZmax = -chunkcull::BIG;
    g_accReach = 0;
    g_accX0 = g_accY0 = chunkcull::BIG;
    g_accX1 = g_accY1 = -chunkcull::BIG;
    g_accWater = false;
    {
        float e = tileReach(area, a);
        g_curBand = e < 0 ? g_band : e;
    }
    g_areaSweep = sweep;
    g_tileWould = would;
    g_inArea = true;
    g_areaIdx[0] = a[0];
    g_areaIdx[1] = a[1];
    o_area(area, edx, update);
    g_inArea = false;
    g_areaSweep = false;
    g_tileWould = false;
    if (g_tileRefresh) {
        t.area = area;
        t.pass = g_ages.pass;
        t.zmin = g_accZmin;
        t.zmax = g_accZmax;
        t.water = g_accWater;
        t.reach = g_accReach;
        t.x0 = g_accX0;
        t.y0 = g_accY0;
        t.x1 = g_accX1;
        t.y1 = g_accY1;
        t.valid = g_accZmin <= g_accZmax; // at least one chunk measured
        g_tileRefresh = false;
    }
}

// Should this pass cull? Needs usable frustum corners and a chunk rectangle
// narrower than the 256-cell age table.
bool beginCull() {
    const int32_t *r = (const int32_t *)CHUNK_RECT;
    if (r[2] - r[0] > 250 || r[3] - r[1] > 250) return false;
    g_band = g_maxR + 8 < BAND_MIN ? BAND_MIN : (g_maxR + 8 > BAND_MAX ? BAND_MAX : g_maxR + 8);
    if (!g_fp.build((const float *)FRUSTUM_CORNERS, chunkcull::MARGIN) ||
        !g_fpBand.build((const float *)FRUSTUM_CORNERS, chunkcull::MARGIN + g_band))
        return false;
    g_fpFull = g_fp;
    // Depth cut: the buckets end at depth 32 / 0.03 along the horizontal
    // camera plane (0xC7CFB8, unit (x, y), z = 0, set at 0x680D22); beyond it
    // 0x6818B0 / 0x6816F0 / 0x681970 return without linking.
    const float *pl = (const float *)DEPTH_PLANE;
    float len2 = pl[0] * pl[0] + pl[1] * pl[1];
    g_cutPass = g_depthOn && chunkcull::finite(pl[3]) && pl[2] == 0 && len2 > 0.998f && len2 < 1.002f;
    if (g_cutPass) {
        g_fp.cut(pl[0], pl[1], chunkcull::DEPTH_LIMIT - pl[3]);
        g_fpBand.cut(pl[0], pl[1], chunkcull::DEPTH_LIMIT - pl[3]);
    } else if (g_depthOn) {
        g_cs.cutOff++;
    }
    g_3dPass = false;
    if (g_3dOn) {
        g_3dPass = g_f3.build((const float *)FRUSTUM_CORNERS);
        if (!g_3dPass) g_cs.f3Invalid++;
    }
    return true;
}

// Check mode, at draw: the chunk draw's frustum test (0x683BF0 -> 0x682F40 at
// 0x683C3C, box = chunk + 0x94; 0 = in the frustum, drawn unless occluded)
// and the object draw's (0x683700 -> 0x682EF0 at 0x6837AE, centre = object +
// 0x5C, radius on the stack; 0 = in the frustum).
int __fastcall drawChunkTest(uint32_t box) {
    int r = ((int(__fastcall *)(uint32_t))o_drawChunkTest)(box);
    if (g_dryDraw && r == 0 && mainThread()) {
        g_cs.drawChunks++;
        uint32_t chunk = box - 0x94;
        if (g_would3d.has(chunk) && g_cs.chunk3dMissed++ < 8)
            LOG("chunkcull verify: chunk (%u, %u) drawn although the 3D cull would skip it (box %.0f %.0f %.0f / %.0f "
                "%.0f %.0f)",
                rd<uint32_t>(chunk + 0x8C), rd<uint32_t>(chunk + 0x90), rd<float>(box), rd<float>(box + 4),
                rd<float>(box + 8), rd<float>(box + 12), rd<float>(box + 16), rd<float>(box + 20));
    }
    return r;
}

void checkObjDrawn(uint32_t centre, float radius, int r) {
    if (g_dryDraw && r == 0 && mainThread()) {
        g_cs.drawObjects++;
        uint32_t obj = centre - 0x5C;
        if (g_objSkip.has(obj) && !g_objKeep.has(obj) && g_cs.obj3dMissed++ < 8)
            LOG("chunkcull verify: object %08X (%.0f %.0f %.0f, r %.0f) drawn although the 3D cull would not move it",
                (unsigned)obj, rd<float>(centre), rd<float>(centre + 4), rd<float>(centre + 8), radius);
    }
}

// Objects reach the draw two ways: the bucket list from 0x6816F0 (0x683700,
// test at 0x6837AE) and the reference list of each drawn chunk (0x6838F0,
// called from 0x685FC1, test at 0x6839A5); the first to see an object in a
// frame clears its +0x94 and the other skips it.
int __fastcall drawObjTest(uint32_t centre, uint32_t edx, float radius) {
    int r = ((int(__fastcall *)(uint32_t, uint32_t, float))o_drawObjTest)(centre, edx, radius);
    checkObjDrawn(centre, radius, r);
    return r;
}
int __fastcall drawRefObjTest(uint32_t centre, uint32_t edx, float radius) {
    int r = ((int(__fastcall *)(uint32_t, uint32_t, float))o_drawRefObjTest)(centre, edx, radius);
    checkObjDrawn(centre, radius, r);
    return r;
}


// The three draw call sites, for check mode. Failure only disables the check.
// 1.0: redirected only while chunkcull_verify is on (syncDrawHooks, SceneEnd); they were
// redirected with the detours, a stub per chunk and per object drawn for a check that is
// off by default.
void installDrawHooks() {
    uintptr_t o1 = 0, o2 = 0;
    g_drawFailed = true; // until all three are in
    callsite::Result r1 = callsite::set((uint8_t *)0x683C3C, 0x683C3C, true, 0x682F40, (uintptr_t)&drawChunkTest, &o1,
                                        write_code);
    if (r1 == callsite::NOT_A_CALL) {
        LOG("chunkcull: no call at 0x683C3C; the draw check is off");
        return;
    }
    o_drawChunkTest = o1;
    callsite::Result r2 = callsite::set((uint8_t *)0x6837AE, 0x6837AE, true, 0x682EF0, (uintptr_t)&drawObjTest, &o2,
                                        write_code);
    if (r2 == callsite::NOT_A_CALL) {
        callsite::set((uint8_t *)0x683C3C, 0x683C3C, false, 0x682F40, (uintptr_t)&drawChunkTest, &o1, write_code);
        LOG("chunkcull: no call at 0x6837AE; the draw check is off");
        return;
    }
    o_drawObjTest = o2;
    uintptr_t o3 = 0;
    callsite::Result r3 = callsite::set((uint8_t *)0x6839A5, 0x6839A5, true, 0x682EF0, (uintptr_t)&drawRefObjTest, &o3,
                                        write_code);
    if (r3 == callsite::NOT_A_CALL) {
        callsite::set((uint8_t *)0x6837AE, 0x6837AE, false, 0x682EF0, (uintptr_t)&drawObjTest, &o2, write_code);
        callsite::set((uint8_t *)0x683C3C, 0x683C3C, false, 0x682F40, (uintptr_t)&drawChunkTest, &o1, write_code);
        LOG("chunkcull: no call at 0x6839A5; the draw check is off");
        return;
    }
    o_drawRefObjTest = o3;
    g_drawHooks = true;
    g_drawFailed = false;
    LOG("chunkcull: draw check sites 0x683C3C (%s), 0x6837AE (%s), 0x6839A5 (%s)", callsite::resultText(r1),
        callsite::resultText(r2), callsite::resultText(r3));
}

// The three draw sites back to what they called (between frames).
void removeDrawHooks() {
    struct S {
        uintptr_t site, target, detour, orig;
    } sites[3] = {
        {0x683C3C, 0x682F40, (uintptr_t)&drawChunkTest, o_drawChunkTest},
        {0x6837AE, 0x682EF0, (uintptr_t)&drawObjTest, o_drawObjTest},
        {0x6839A5, 0x682EF0, (uintptr_t)&drawRefObjTest, o_drawRefObjTest},
    };
    for (const S &x : sites)
        if (callsite::check((const uint8_t *)x.site, x.site, x.target, x.detour) != callsite::OURS) {
            LOG("chunkcull: draw check site 0x%06X was redirected again by something else; the draw sites stay",
                (unsigned)x.site);
            g_drawFailed = true; // stay ours (the check still works when switched on)
            return;
        }
    for (S &x : sites) callsite::set((uint8_t *)x.site, x.site, false, x.target, x.detour, &x.orig, write_code);
    g_drawHooks = false;
    g_dryDraw = false;
    LOG("chunkcull: draw check sites back to the client's");
}

void syncDrawHooks() {
    const bool want = g_verifyOn && g_sw_chunkcull.installed;
    if (want == g_drawHooks || g_drawFailed) return;
    if (want) installDrawHooks();
    else removeDrawHooks();
}

// verify: the frustum box must be the bounding box of the corners we read.
void checkCorners() {
    const float *c = (const float *)FRUSTUM_CORNERS, *f = (const float *)FRUSTUM_BOX;
    float lo[3] = {chunkcull::BIG, chunkcull::BIG, chunkcull::BIG}, hi[3] = {-chunkcull::BIG, -chunkcull::BIG, -chunkcull::BIG};
    for (int i = 0; i < 8; i++)
        for (int k = 0; k < 3; k++) {
            if (c[3 * i + k] < lo[k]) lo[k] = c[3 * i + k];
            if (c[3 * i + k] > hi[k]) hi[k] = c[3 * i + k];
        }
    for (int k = 0; k < 3; k++) {
        float d0 = lo[k] - f[k], d1 = hi[k] - f[3 + k];
        if (d0 > 0.01f || d0 < -0.01f || d1 > 0.01f || d1 < -0.01f) {
            if (g_cs.cornerMismatch++ < 4)
                LOG("chunkcull verify: frustum box (%.1f %.1f %.1f / %.1f %.1f %.1f) is not the corners' box "
                    "(%.1f %.1f %.1f / %.1f %.1f %.1f)",
                    f[0], f[1], f[2], f[3], f[4], f[5], lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
            return;
        }
    }
}

void __fastcall passDetour(uint32_t self) {
    if (!mainThread()) {
        o_pass(self);
        return;
    }
    float frameTime = *(const float *)FRAME_TIME;
    g_throttle.beginPass(frameTime);
    g_ages.beginPass(frameTime); // every pass, so the ages stay exact when culling stops and starts
    g_cullPass = false;
    if (g_sw_chunkcull.on && g_ages.slots) {
        g_cullPass = beginCull();
        if (g_cullPass) {
            g_cs.passes++;
#ifdef DP_DIAG
            // 1.0: diag builds only (it wrote 9 lines to ducielperf.log every ~10 s all session).
            if (g_cs.passes % 600 == 1) {
                // Diagnostic: the depth plane against the frustum (which way it
                // points, how deep the far corners are), every ~10 s.
                const float *pl = (const float *)DEPTH_PLANE, *c = (const float *)FRUSTUM_CORNERS;
                const float *cam = (const float *)0xC7CF20;
                float dmin = chunkcull::BIG, dmax = -chunkcull::BIG;
                for (int i = 0; i < 8; i++) {
                    float d = depthOf(c + 3 * i);
                    if (d < dmin) dmin = d;
                    if (d > dmax) dmax = d;
                }
                LOG("chunkcull: plane (%.3f %.3f %.3f, d %.1f), camera (%.1f %.1f %.1f) depth %.1f; corner depths %.0f "
                    "to %.0f; cut %s (%llu passes without it); far clip %.0f",
                    pl[0], pl[1], pl[2], pl[3], cam[0], cam[1], cam[2], depthOf(cam), dmin, dmax,
                    g_cutPass ? "on" : "off", (unsigned long long)g_cs.cutOff, *(const float *)0xC7B498);
                for (int i = 0; i < 8; i++)
                    LOG("chunkcull:   corner %d (%.0f %.0f %.0f) depth %.0f", i, c[3 * i], c[3 * i + 1], c[3 * i + 2],
                        depthOf(c + 3 * i));
            }
#endif
            g_stamp.begin();
            g_verifyPass = g_verifyOn;
            if (g_verifyPass) {
                g_cs.verifyPasses++;
                g_moved.begin();
                g_candSet.begin();
                g_nCand = 0;
                checkCorners();
            }
            g_dryPass = g_verifyPass && g_3dPass && g_drawHooks;
            if (g_dryPass) {
                g_nDry = g_nKept = 0;
                g_cs.dryPasses++;
                g_would3d.begin();
                g_objSkip.begin();
                g_objKeep.begin();
            }
        } else {
            g_cs.off++;
        }
    }
    g_inPass = true;
    o_pass(self);
    g_inPass = false;
    g_defer.flush(&moveNow); // also after wmosort was switched off during the pass
    if (g_verifyPass) checkWmos();
    g_dryDraw = g_dryPass; // the draw of this frame checks against this pass's records
    g_cullPass = g_verifyPass = g_dryPass = g_3dPass = false;
}

bool checkCode(uintptr_t addr, const uint8_t *code, size_t n, const char *name, bool *client) {
    const uint8_t *p = (const uint8_t *)addr;
    *client = memcmp(p, code, n) == 0;
    if (*client || p[0] == 0xE9) return true;
    LOG("mapchunks: %s 0x%06X is neither the client's code nor a jump (%02X %02X %02X %02X); not installed", name,
        (unsigned)addr, p[0], p[1], p[2], p[3]);
    return false;
}

bool createDetours() {
    bool c1, c2, c3, c4;
    if (!checkCode(ADDR_PASS, k_pass, sizeof k_pass, "wmPass3", &c1) ||
        !checkCode(ADDR_AREA, k_area, sizeof k_area, "area chunk loop", &c4) ||
        !checkCode(ADDR_CHUNK, k_chunk, sizeof k_chunk, "chunk update", &c2) ||
        !checkCode(ADDR_WMO, k_wmo, sizeof k_wmo, "WMO bucket", &c3))
        return false;
    HANDLE heap = GetProcessHeap();
    uint32_t *mem = (uint32_t *)HeapAlloc(heap, 0, sizeof(uint32_t) * 6 * WMO_CAP);
    chunkcull::Ages::Slot *slots = (chunkcull::Ages::Slot *)HeapAlloc(
        heap, HEAP_ZERO_MEMORY, sizeof(chunkcull::Ages::Slot) * chunkcull::Ages::SLOTS);
    chunkcull::ReachCache::Slot *reach = (chunkcull::ReachCache::Slot *)HeapAlloc(
        heap, HEAP_ZERO_MEMORY, sizeof(chunkcull::ReachCache::Slot) * chunkcull::ReachCache::SLOTS);
    if (!mem || !slots || !reach) {
        LOG("mapchunks: buffer allocation failed; not installed");
        if (mem) HeapFree(heap, 0, mem);
        if (slots) HeapFree(heap, 0, slots);
        if (reach) HeapFree(heap, 0, reach);
        return false;
    }
    g_defer.init(mem, mem + WMO_CAP, mem + 2 * WMO_CAP, mem + 4 * WMO_CAP, WMO_CAP);
    g_ages.slots = slots;
    g_reach.slots = reach;
    // Innermost first: the pass detour is the one that sets g_inPass.
    if (!hook_set_enabled(ADDR_WMO, (void *)&wmoDetour, (void **)&o_wmo, true, "WmoDepthBucket") ||
        !hook_set_enabled(ADDR_CHUNK, (void *)&chunkDetour, (void **)&o_chunk, true, "MapChunkUpdate") ||
        !hook_set_enabled(ADDR_AREA, (void *)&areaDetour, (void **)&o_area, true, "MapAreaChunks") ||
        !hook_set_enabled(ADDR_PASS, (void *)&passDetour, (void **)&o_pass, true, "MapChunkPass")) {
        LOG("mapchunks: a detour failed; not installed");
        hook_set_enabled(ADDR_WMO, (void *)&wmoDetour, (void **)&o_wmo, false, "WmoDepthBucket");
        hook_set_enabled(ADDR_CHUNK, (void *)&chunkDetour, (void **)&o_chunk, false, "MapChunkUpdate");
        hook_set_enabled(ADDR_AREA, (void *)&areaDetour, (void **)&o_area, false, "MapAreaChunks");
        return false;
    }
    LOG("mapchunks: installed (0x6984F0 %s, 0x6C1F70 %s, 0x6AFAD0 %s, 0x6816F0 %s)", c1 ? "client's code" : "chained",
        c4 ? "client's code" : "chained", c2 ? "client's code" : "chained", c3 ? "client's code" : "chained");
    return true; // the draw check sites: syncDrawHooks
}

void applyWant() {
    if (!g_want || g_frames < 2) return;
    g_want = false;
    if (createDetours()) {
        g_sw_wmosort.installed = g_sw_chunkthrottle.installed = g_sw_chunkcull.installed = true;
        g_sw_wmosort.on = g_wantWmo;
        g_sw_chunkthrottle.on = g_wantThrottle;
        g_sw_chunkcull.on = g_wantCull;
    } else {
        g_failed = true;
    }
}

bool setOne(Switch &sw, bool &want, bool on, const char *name) {
    want = on;
    if (on) {
        if (g_failed) return false;
        if (sw.installed) {
            sw.on = true;
        } else {
            g_want = true;
            applyWant();
            if (g_failed) return false;
        }
    } else {
        sw.on = false;
    }
    LOG("%s: %s", name, on ? "on" : "off");
    return true;
}

using lua::setField;

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    setField(L, 1, "installed", g_sw_wmosort.installed ? 1 : 0);
    setField(L, 1, "wmosort", wmoSortOn() ? 1 : 0);
    setField(L, 1, "chunkthrottle", chunkThrottleOn() ? 1 : 0);
    setField(L, 1, "chunkcull", chunkCullOn() ? 1 : 0);
    setField(L, 1, "cullVerify", g_verifyOn ? 1 : 0);
    setField(L, 1, "wmoRecorded", (double)g_defer.recorded);
    setField(L, 1, "wmoReplayed", (double)g_defer.replayed);
    setField(L, 1, "chunksUpdated", (double)g_throttle.updated);
    setField(L, 1, "chunksSkipped", (double)g_throttle.skipped);
    setField(L, 1, "chunksCaughtUp", (double)g_throttle.caughtUp);
    setField(L, 1, "cullPasses", (double)g_cs.passes);
    setField(L, 1, "cullVisited", (double)g_cs.visited);
    setField(L, 1, "cullInView", (double)g_cs.inView);
    setField(L, 1, "cullLifetime", (double)g_cs.lifetime);
    setField(L, 1, "cullSkipped", (double)g_cs.skipped);
    setField(L, 1, "cullFresh", (double)g_ages.fresh);
    setField(L, 1, "cullOff", (double)g_cs.off);
    setField(L, 1, "areasWalked", (double)g_cs.areasWalked);
    setField(L, 1, "areasSwept", (double)g_cs.areasSwept);
    setField(L, 1, "areasSkipped", (double)g_cs.areasSkipped);
    setField(L, 1, "wmoStamped", (double)g_cs.wmoStamped);
    setField(L, 1, "wmoMoved", (double)g_cs.wmoMoved);
    setField(L, 1, "gridReady", g_grid.ready ? 1 : 0);
    setField(L, 1, "gridBroken", g_grid.broken ? 1 : 0);
    setField(L, 1, "verifyPasses", (double)g_cs.verifyPasses);
    setField(L, 1, "culledInBox", (double)g_cs.culledInBox);
    setField(L, 1, "wmoChecked", (double)g_cs.wmoChecked);
    setField(L, 1, "wmoMissed", (double)g_cs.wmoMissed);
    setField(L, 1, "cornerMismatch", (double)g_cs.cornerMismatch);
    setField(L, 1, "bandChunks", (double)g_cs.bandChunks);
    setField(L, 1, "bandMoves", (double)g_cs.bandMoves);
    setField(L, 1, "bandCached", (double)g_cs.bandCached);
    setField(L, 1, "band", (double)g_band);
    setField(L, 1, "missedMaxR", (double)g_cs.missedMaxR);
    setField(L, 1, "depthCut", g_depthOn ? 1 : 0);
    setField(L, 1, "cutOff", (double)g_cs.cutOff);
    setField(L, 1, "depthCutChunks", (double)g_cs.depthCut);
    setField(L, 1, "chunkMissed", (double)g_cs.chunkMissed);
    setField(L, 1, "cull3dOn", g_3dOn ? 1 : 0);
    setField(L, 1, "cull3d", (double)g_cs.cull3d);
    setField(L, 1, "f3Invalid", (double)g_cs.f3Invalid);
    setField(L, 1, "drawCheck", g_drawHooks ? 1 : 0);
    setField(L, 1, "dryPasses", (double)g_cs.dryPasses);
    setField(L, 1, "drawChunks", (double)g_cs.drawChunks);
    setField(L, 1, "drawObjects", (double)g_cs.drawObjects);
    setField(L, 1, "chunk3dMissed", (double)g_cs.chunk3dMissed);
    setField(L, 1, "obj3dMissed", (double)g_cs.obj3dMissed);
    setField(L, 1, "water3d", (double)g_cs.water3d);
    setField(L, 1, "tiles3d", (double)g_cs.tiles3d);
    setField(L, 1, "reachWalks", (double)g_cs.reachWalks);
    setField(L, 1, "frustumChecked", (double)g_cs.frustumChecked);
    setField(L, 1, "frustumMissed", (double)g_cs.frustumMissed);
    setField(L, 1, "keptChecked", (double)g_cs.keptChecked);
    setField(L, 1, "keptInside", (double)g_cs.keptInside);
    return 1;
}

} // namespace

bool installMapChunks() {
    g_wantWmo = config_int("wmosort", 0) != 0;
    g_wantThrottle = config_int("chunkthrottle", 0) != 0;
    g_wantCull = config_int("chunkcull", 1) != 0;
    g_stampOn = config_int("chunkcull_stamp", 1) != 0;
    g_verifyOn = config_int("chunkcull_verify", 0) != 0;
    g_depthOn = config_int("chunkcull_depth", 1) != 0;
    g_3dOn = config_int("chunkcull_3d", 1) != 0;
    g_want = g_wantWmo || g_wantThrottle || g_wantCull;
    if (g_want)
        LOG("mapchunks: wmosort %d, chunkthrottle %d, chunkcull %d (stamp %d, verify %d) (installed at the second "
            "rendered frame)",
            g_wantWmo, g_wantThrottle, g_wantCull, g_stampOn, g_verifyOn);
    return g_want;
}

bool wmoSortOn() { return g_sw_wmosort.active() || (g_want && g_wantWmo); }
bool chunkThrottleOn() { return g_sw_chunkthrottle.active() || (g_want && g_wantThrottle); }
bool chunkCullOn() { return g_sw_chunkcull.active() || (g_want && g_wantCull); }
bool setWmoSort(bool on) { return setOne(g_sw_wmosort, g_wantWmo, on, "wmosort"); }
bool setChunkThrottle(bool on) { return setOne(g_sw_chunkthrottle, g_wantThrottle, on, "chunkthrottle"); }
bool setChunkCull(bool on) { return setOne(g_sw_chunkcull, g_wantCull, on, "chunkcull"); }
bool chunkCullVerifyOn() { return g_verifyOn; }
bool setChunkCullVerify(bool on) {
    g_verifyOn = on;
    LOG("chunkcull_verify: %s", on ? "on" : "off");
    return true;
}
bool chunkCullDepthOn() { return g_depthOn; }
bool setChunkCullDepth(bool on) {
    g_depthOn = on;
    LOG("chunkcull_depth: %s", on ? "on" : "off");
    return true;
}
bool chunkCull3dOn() { return g_3dOn; }
bool setChunkCull3d(bool on) {
    g_3dOn = on;
    LOG("chunkcull_3d: %s", on ? "on" : "off");
    return true;
}

// SceneEnd (scripts.cpp): main thread id, frame count, deferred install.
void mapChunksOnSceneEnd() {
    if (!g_tid) g_tid = timing::threadId();
    if (timing::threadId() != g_tid) return;
    if (g_frames < 2) g_frames++;
    applyWant();
    if (g_dryDraw) checkDryChunks(); // after this frame's draw
    syncDrawHooks();                 // chunkcull_verify on: the draw check sites in, else out
}

void registerMapChunksLua() { lua::registerFunction("DucielPerf_GetMapChunkStats", &luaStats); }

} // namespace perf
