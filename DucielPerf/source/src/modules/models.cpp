// World models: lets addons place client-side 3D models in the world (the way
// world markers are drawn), optionally following a unit, plus generated ground
// rings of any radius and colour. Nothing is spawned unless an addon asks.
//
// Lua API (globals):
//   DP_SpawnModel(path, x, y, z [, facing]) -> id | nil, reason
//   DP_SetModelPosition(id, x, y, z [, facing])
//   DP_AttachModel(id, unit [, zOffset [, followFacing]]) -> 1 | nil, reason
//                                          follow a unit ("target", "0xF130..." GUID...)
//                                          every frame (followFacing: also turn with it);
//                                          nil unit detaches. The model is removed when
//                                          the unit is no longer known.
//   DP_RemoveModel(id), DP_RemoveAllModels()
//   DP_ModelExists(id) -> 1, drawn, respawnIn, culls | nil (0.9.58: drawn = 1 when the game
//                                          has its entity, else nil; respawnIn = seconds
//                                          before a culled model is made again; culls = times
//                                          the game culled it)
//
// 0.9.58: one pool of MAX_MODELS (512) slots for every addon, and no addon may hold
// more than models_addon_cap percent of it (default 50; modelpool_core.h). A refused
// spawn returns nil and the reason: "pool full", "addon cap", "not in game",
// "ground shapes full", "bad spec", "bad path" (counted in DP_GetModelStats, logged).
//   DP_RingModelPath(radius, r, g, b [, a]) -> path of a generated flat ring (r,g,b,a 0..1)
//   DP_DRingModelPath(front, back, r, g, b [, a]) -> path of a generated D ring: radius
//                                          `front` ahead of the facing, `back` behind
//   DP_GetNearbyCreatures(range [, unit]) -> { guid, ... }, ok: creatures (NPCs, pets) within
//                                          range yards of you, or of unit (token or "0x..."
//                                          GUID, 1.0); ok false: unit not found, centred on
//                                          you. The centre creature is listed, players never
//   DP_ScanCreatures(out [, range [, names]]) -> n: creatures into out[1..n] = { guid, name, dead,
//                                          combat, hp, hpMax, x, y, z }, tables reused (0.9.64);
//                                          1.3: + entry, target, facing; names: also entries
//   DP_GetRaidTargets(out) -> n: who wears each raid target icon, out[1..8] = guid | false (1.3)
//   DP_UnitWorldPosition(unit) -> x, y, z, facing, boundingRadius, collisionHeight (1.1: the
//                                          height the server's line of sight starts from)
//   DP_LineOfSight(x1, y1, z1, x2, y2, z2 [, flags]) -> visible, fraction, hx, hy, hz (1.1):
//                                          CWorld::Intersect between two points (default flags
//                                          0x100011: as the server's aggro, no terrain); nil,
//                                          reason for a segment not tested ("too long" > 150 yd)
//   DP_UnitLineOfSight(unitA, unitB [, flags]) -> visible, fraction (1.1): head to head
//                                          (z + collision height), as the server tests aggro
//   DP_UnitTarget(unit or GUID) -> "0x..." GUID of its target (UNIT_FIELD_TARGET), or nil
//   DP_GetModelStats() -> models, drawn, created, culled, respawned, update time (0.9.29);
//                                          0.9.58: capacity, addonCap, peak, refusals[reason],
//                                          byAddon[name] = { models, drawn, refused, spawned }
//   DP_ShapeModelPath(spec) -> path of a flat filled circle / cone / rectangle (spec table:
//                                          shape, sizes, r, g, b, fill, edge, rotation; see readSpec)
//   DP_SpawnGroundShape(spec, x, y [, z [, facing]]) -> id | nil: the shape laid over the
//                                          ground and buildings (sampled once, at spawn)
//   DP_AttachGroundShape(spec, unit [, turn [, interval [, move]]]) -> id | nil, reason: a
//                                          ground shape that follows a unit and is fitted to
//                                          the ground again as it moves or turns (0.9.63)
//   DP_UpdateGroundShape(id, spec) -> 1 | nil, reason: a new spec for a ground shape, fitted
//                                          again without removing it (0.9.64)
//   0.9.64: ground shapes are fitted in the world update, not in the Lua call: shown flat
//   until then, within a per-frame budget (frame counters wuModels, groundFit, modelCreate)
//   DP_GroundHeight(x, y [, z]) -> height of the ground under x, y near z
//   DP_GetAreaEffects([range]) -> spell areas (dynamic objects): spellId, caster, x, y, z,
//                                          radius...
//   DP_ScanAreaEffects(out [, range [, filter]]) -> n: the same into the addon's own tables (0.9.39)
//   DP_SetAreaCallback(func [, filter]): told as they come and go (1.3): areacb.cpp
//   DP_GetGameObjects([range [, filter]]) -> { { guid, entry, name, x, y, z, facing, state,
//                                          flags, dynFlags, type, displayId, animProgress, artKit,
//                                          faction, level }, ... } game objects within range (0.9.59);
//                                          filter: entry, name, or a table of entries / names
//   DP_ScanGameObjects(out [, range [, filter]]) -> n: the same into the addon's own tables (0.9.59)
//   Shape specs take onTop = true (0.9.59): drawn through walls (no depth test, m2patch_core.h)
//   0.9.63: and patterns: stripes, stripeGap, stripeAngle, stripeFill (stripes across the
//   fill), dash, dashGap (a dashed edge), fillEnd (a fill that fades); ringmodel.h builds
//   them into the mesh, shapepath_core.h puts them in the file name
//   1.1: los = true (circles and cones): each direction's radius stops at the line of sight
//   of the shape's unit (losradii_core.h); losRays (directions per turn, 0 = from the
//   radius), losFrom (eye height, 0 = the unit's collision height), losTo (target height
//   above the ground, 0 = yours), losFlags (default 0x100011). zCut (any shape): ground
//   more than zCut yards above or below the shape's point not drawn. Counted in
//   DP_GetModelStats (losFits, losRays, losCacheHits, losMs...)
//   1.1: merge = "<group>" (a string or a number, any shape): the ground shapes of one addon
//   with the same group draw their union (shapemerge_core.h): each leaves out its edges
//   inside the others and its fill inside those spawned before it. Cut again when a shape
//   of the group near it moves (refit, and when it settles: shapemerge_group.h), changes,
//   comes or goes; counted in DP_GetModelStats (mergeShapes, mergeCuts, mergeRecuts,
//   mergeRecutsSame, mergeWaiting, mergeMs, mergeWhole, mergeMarks, mergeSettles,
//   mergeVersion).
//   A shape all inside its group draws nothing (one triangle of no area); a cut that is not
//   a model the game can draw (ringmodel::fileSafe) leaves the shape whole (mergeWhole)
//   1.1: fadeIn = <yards> (with fillEnd): the fade measured from the contour, fillEnd on it
//   down to fill fadeIn yards inside (ringmodel::contourDepth: the outer edge or line of sight
//   outline, a hole, a cone's or rect's sides); merged, from the group's outline (a halo along
//   the union's outline, shapemerge::fadeFill; counted in mergeFades). fadeVersion 1
//
//   1.2: icon = spell id | texture: the spell's icon melted in a ground shape (readShapeIcon:
//   iconAlpha, iconSize, iconFade, iconBlend, iconTint, iconFace, iconRotation): laid on the ground
//   and cut with it, a second batch of the same model (ringmodel::addIcon). Ground shapes only
//   (DP_ShapeModelPath's flat file has none). shapeIcons, shapeIconsMissing, shapeIconVersion 1
//
//   DP_SpawnIcon(spec, x, y [, z]) -> id | nil, reason (1.2): a spell icon that always faces
//                                          you, above a point (default z: the ground there)
//   DP_AttachIcon(spec, unit) -> id | nil, reason (1.2): the same above a unit (token or
//                                          "0x..." GUID; over its name) or a game object (GUID),
//                                          which it follows; removed when the game forgets it
//   DP_UpdateIcon(id, spec) -> 1 | nil, reason (1.2): the fields given change, the others stay
//                                          spec: a spell id, a texture path, or a table (readIcon);
//                                          removed and moved like any model (DP_RemoveModel,
//                                          DP_SetModelPosition); worldicon_core.h; iconVersion 1
//
// Ring paths are Spells\DPRing_<radius>_<RRGGBBAA>.m2 and
// Spells\DPRingD_<front>_<back>_<RRGGBBAA>.m2 (radius 0.5-100 yards); they are built
// in memory the first time the game loads them (ringmodel.h).
//
// Hitbox selection circle (setting hitbox_circle): the game's own red/green circle
// under the target is drawn by CGUnit_C::RenderSelectionCircle (0x608E00) with radius
// unit[+0xCF0] * OBJECT_FIELD_SCALE_X, where +0xCF0 comes from the model's size. The
// detour puts the unit's combat reach (1) or bounding radius (2) there for that one
// call and restores it; 0 leaves the game's circle alone.
//
// Facing in that circle (1.2, setting circle_facing, on; docs/facing-marks.md): the same
// circle, drawn with a texture that has a tip (circletip_core.h) and turned to the facing the
// unit shows, instead of to the camera. Off: the game draws its own, nothing is made or read.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "../core/core.h"
#include "../core/embedded.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "modules.h"
#include "facing_core.h"
#include "circletip_core.h"
#include "fitsched_core.h"
#include "groundcache_core.h"
#include "losradii_core.h"
#include "shapepath_core.h"
#include "shapemerge_core.h"
#include "shapemerge_group.h"
#include "modelpool_core.h"
#include "unitarg_core.h"
#include "ringmodel.h"
#include "scan_lua.h"
#include "worldicon_core.h"
#include "iconblp_core.h"
#include "framestats.h"
#include "../core/timing.h"

namespace models {
namespace {

// --- Addresses (same functions as worldmarkers.cpp) ------------------------------------
constexpr uintptr_t FN_CREATE_ENTITY_INSTANCE = 0x006707c0; // __fastcall(path, pos*, [facing, flags, updateNow, 0, 0])
constexpr uintptr_t FN_CLEANUP_WORLD_AND_ENTITIES = 0x0066fc40;
constexpr uintptr_t FN_CLEANUP_ENTITY = 0x00670d50;         // __fastcall(entity)
constexpr uintptr_t FN_ON_WORLD_UPDATE = 0x00482EA0;
constexpr uintptr_t FN_SET_UNIT_POSITION = 0x00698e20;      // __fastcall(entity, pos*, [facing])
constexpr uintptr_t FN_RENDER_SELECTION_CIRCLE = 0x00608E00; // CGUnit_C, __thiscall(unit)
constexpr uintptr_t FN_UNIT_SHOWN_FACING = 0x00600CB0;       // __thiscall(unit) -> float: unit + 0xC98, the one shown, in the world
constexpr uintptr_t RAID_TARGETS = 0x00B71368;                // 8 GUIDs (uint64), raid target icon 1..8; 0: not worn
constexpr uintptr_t UNIT_SELECTION_RADIUS = 0xCF0;           // float, times the object scale
constexpr uint32_t TYPE_UNIT = 3;
constexpr uintptr_t MOVEMENT_FACING = 0x1C;                  // float radians, after MOVEMENT_POS_Z
constexpr uintptr_t DESC_UNIT_LEVEL = 0x22 * 4;               // UNIT_FIELD_LEVEL (uint32)
// UNIT_FIELD_TARGET (uint64): unit field 0x0A, size 2, in the client's field table (0x83A4E4).
constexpr uintptr_t DESC_UNIT_TARGET = 0x10 * 4;

constexpr uintptr_t FN_WORLD_INTERSECT = 0x00672170; // __fastcall(start*, end*, 0, hit*, fraction*, flags) -> al, ret 0x10
constexpr uint32_t GROUND_FLAGS = 0x100111;          // terrain, buildings (WMO), doodad collision: as the client's LOS checks
// 1.1: a unit's collision height, [[unit + 0x118] + 0xB4] (the movement block), as UnitXP_SP3's
// vanilla1121_unitCollisionBoxHeight reads it: where the server's line of sight starts and ends.
constexpr uintptr_t MOVEMENT_COLLISION_HEIGHT = 0xB4;
constexpr uint32_t TYPE_DYNAMICOBJECT = 6;
constexpr uintptr_t DESC_DYN_CASTER = 0x06 * 4;      // uint64
constexpr uintptr_t DESC_DYN_BYTES = 0x08 * 4;
constexpr uintptr_t DESC_DYN_SPELL = 0x09 * 4;
constexpr uintptr_t DESC_DYN_RADIUS = 0x0A * 4;      // float
constexpr uintptr_t DESC_DYN_POS = 0x0B * 4;         // x, y, z, facing (floats)

// 0.9.59: game objects (type 5). Fields from the client's own field table
// (0x83B894...: name, index after OBJECT_END = 6, size): DISPLAYID 2, FLAGS 3,
// ROTATION 4 (4), STATE 8, POS_X..Z 9-11, FACING 12, DYN_FLAGS 13, FACTION 14,
// TYPE_ID 15, LEVEL 16, ARTKIT 17, ANIMPROGRESS 18. OBJECT_FIELD_ENTRY is 3.
constexpr uint32_t TYPE_GAMEOBJECT = 5;
constexpr uintptr_t DESC_ENTRY = 0x03 * 4;
constexpr uintptr_t DESC_GO_DISPLAYID = 0x08 * 4, DESC_GO_FLAGS = 0x09 * 4, DESC_GO_STATE = 0x0E * 4,
                    DESC_GO_POS = 0x0F * 4, DESC_GO_FACING = 0x12 * 4, DESC_GO_DYN_FLAGS = 0x13 * 4,
                    DESC_GO_FACTION = 0x14 * 4, DESC_GO_TYPE = 0x15 * 4, DESC_GO_LEVEL = 0x16 * 4,
                    DESC_GO_ARTKIT = 0x17 * 4, DESC_GO_ANIMPROGRESS = 0x18 * 4;
// CGGameObject_C name: 0x5F8100 __thiscall(go) is `mov eax,[ecx+0x214]; test eax,eax;
// jz; mov eax,[eax+8]; ret` (the cached GameObject info, its name). Read the same way.
constexpr uintptr_t FN_GO_GET_NAME = 0x5F8100, GO_INFO = 0x214, GO_INFO_NAME = 0x08;
const uint8_t k_go_name[] = {0x8B, 0x81, 0x14, 0x02, 0x00, 0x00, 0x85, 0xC0, 0x74, 0x04, 0x8B, 0x40, 0x08, 0xC3};

// 0.9.58: 128 -> 512. Free slots cost a branch per frame; the per-frame work grows
// with the models alive (an attached one: an object lookup and a position set), and
// creations stay at CREATES_PER_FRAME. 512 x 136 bytes.
constexpr int MAX_MODELS = 512;
constexpr int MAX_GENERATED = 2048;
constexpr int MAX_DRAPED = 1024;   // ground shapes (each is its own file, kept for the session)
constexpr int LOG_DRAPED = 40;     // first ground shapes logged with their cost
constexpr uint32_t ZOMBIE_CHECK_INTERVAL_MS = 1000;
constexpr float MIN_RING = 0.5f, MAX_RING = 100.0f;

// --- Generated ring files ---------------------------------------------------------------

CRITICAL_SECTION g_files_lock;
EmbeddedFile *g_generated[MAX_GENERATED];
int g_generated_count;
EmbeddedFile g_texture;
EmbeddedFile g_fill_texture;
// Ground shapes (0.9.31: freed when unused). Each is its own file,
// Spells\DPRingG_<serial>.m2, the serial always growing (the client caches
// models by path: a reused name could show an old mesh). refs = model slots
// using the file; at 0 the file is freed DRAPED_GRACE_MS later (the game reads
// the file when it creates the model, including a respawn after a cull, so
// only unused files go). MAX_DRAPED counts the files kept: in use or waiting.
struct Draped {
    std::string key, path; // key: spec + spot; path: the file's name
    EmbeddedFile *file;
    int refs;
    uint32_t free_at; // refs == 0: GetTickCount after which it is freed
};
std::vector<Draped> g_draped; // under g_files_lock (findGeneratedFile reads it from file threads)
uint32_t g_draped_serial;     // files made this session
uint64_t g_draped_freed;
constexpr uint32_t DRAPED_GRACE_MS = 10000;
constexpr const char *DRAPED_PREFIX = "Spells\\DPRingG_";
constexpr const char *GREY_PREFIX = "Spells\\DPRingX_"; // 1.2: greyIcon

bool startsWithNoCase(const char *s, const char *prefix) {
    for (; *prefix; s++, prefix++) {
        char a = *s, b = *prefix;
        if (a == '/') a = '\\';
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
    }
    return true;
}

bool equalsNoCase(const char *a, const char *b) { return startsWithNoCase(a, b) && strlen(a) == strlen(b); }

// Bytes and path live for the whole process (the game may keep pointers to served data).
EmbeddedFile *keep(const char *path, const std::vector<uint8_t> &bytes) {
    EmbeddedFile *f = (EmbeddedFile *)calloc(1, sizeof(EmbeddedFile));
    unsigned char *p = (unsigned char *)malloc(bytes.size());
    char *pp = _strdup(path);
    if (!f || !p || !pp) return nullptr;
    memcpy(p, bytes.data(), bytes.size());
    f->path = pp;
    f->data = p;
    f->end = p + bytes.size();
    f->module = MOD_MODELS;
    return f;
}

void ringPath(char *out, size_t n, float radius, uint32_t rgba) {
    // %g keeps "18" for whole radii; one decimal is plenty.
    snprintf(out, n, "Spells\\DPRing_%g_%08X.m2", (double)((int)(radius * 10.0f + 0.5f)) / 10.0, rgba);
}

// One decimal for both radii, like ringPath.
float tenth(float v) { return (float)((int)(v * 10.0f + 0.5f)) / 10.0f; }
void dRingPath(char *out, size_t n, float front, float back, uint32_t rgba) {
    snprintf(out, n, "Spells\\DPRingD_%g_%g_%08X.m2", (double)tenth(front), (double)tenth(back), rgba);
}

// Filled shapes: Spells\DPRingS_<kind>_<a>_<b>_<c>_<RRGGBB>_<FILL><EDGE>.m2
float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// Spec <-> path: shapepath_core.h (0.9.63: stripes, dashes and fade go in the path too).
using shapepath::normalizeSpec;
using shapepath::parseShapePath;
using shapepath::shapePath;

// --- Ground --------------------------------------------------------------------------------

// Vertical ray from top down to bottom at (x, y): the first terrain / building / doodad hit.
bool groundRay(float x, float y, float top, float bottom, float *z) {
    float s[3] = {x, y, top}, e[3] = {x, y, bottom}, hit[3] = {0, 0, 0}, frac = 1.0f;
    uint32_t ok = fn<uint32_t(__fastcall *)(float *, float *, int, float *, float *, uint32_t)>(FN_WORLD_INTERSECT)(
        s, e, 0, hit, &frac, GROUND_FLAGS);
    if ((ok & 0xFF) == 0) return false;
    // 0.9.30: the hit point's z, as the client's own vertical ray does (0x4EEEE3 reads
    // the hit point after 0x672170). 0.9.27-0.9.29 computed it from the fraction.
    bool have_hit = hit[0] != 0 || hit[1] != 0 || hit[2] != 0;
    float from_frac = frac >= 0 && frac <= 1 ? top + (bottom - top) * frac : hit[2];
    *z = have_hit ? hit[2] : from_frac;
    static int logged;
    if (have_hit && fabsf(hit[2] - from_frac) > 0.05f && logged < 10) {
        logged++;
        LOG("models: ground ray at %.1f, %.1f (%.2f down to %.2f): hit z %.3f, from the fraction %.3f (fraction %.4f)",
            (double)x, (double)y, (double)top, (double)bottom, (double)hit[2], (double)from_frac, (double)frac);
    }
    return true;
}

// Ground under (x, y) near height z: first just above z (so an upper floor or a ceiling
// is skipped), then from higher up.
bool groundHeight(float x, float y, float z, float *out) {
    return groundRay(x, y, z + 3.0f, z - 60.0f, out) || groundRay(x, y, z + 50.0f, z - 60.0f, out);
}

// 1.1: CWorld::Intersect between two points, guarded as UnitXP_SP3 learned to: finite
// coordinates in the world's range, a segment of 0.01 to 150 yards (it saw a crash with a
// longer one), the fraction and hit point set before the call, only LOS_ALLOWED_FLAGS.
// -1: not cast (bad segment or flags), 0: nothing in between, 1: hit, *frac = the share
// of the segment before the hit (from the hit point, as groundRay: 0.9.30).
int worldIntersect(const float *a, const float *b, uint32_t flags, float *frac, float *hitp = nullptr) {
    for (int i = 0; i < 3; i++)
        if (!isfinite(a[i]) || !isfinite(b[i]) || fabsf(a[i]) > 40000.0f || fabsf(b[i]) > 40000.0f) return -1;
    const float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2], len = sqrtf(dx * dx + dy * dy + dz * dz);
    flags &= ringmodel::LOS_ALLOWED_FLAGS;
    if (!(len >= 0.01f && len <= losradii::MAX_SEGMENT) || !flags) return -1;
    float s[3] = {a[0], a[1], a[2]}, e[3] = {b[0], b[1], b[2]}, hit[3] = {0, 0, 0}, f = 1.0f;
    uint32_t ok = fn<uint32_t(__fastcall *)(float *, float *, int, float *, float *, uint32_t)>(FN_WORLD_INTERSECT)(
        s, e, 0, hit, &f, flags);
    if ((ok & 0xFF) == 0) return 0;
    if (hit[0] != 0 || hit[1] != 0 || hit[2] != 0) {
        float hx = hit[0] - a[0], hy = hit[1] - a[1], hz = hit[2] - a[2];
        f = sqrtf(hx * hx + hy * hy + hz * hz) / len;
    } else {
        for (int i = 0; i < 3; i++) hit[i] = a[i] + (b[i] - a[i]) * (f >= 0 && f <= 1 ? f : 1.0f);
    }
    *frac = f >= 0 ? f <= 1 ? f : 1.0f : 0.0f;
    if (hitp) memcpy(hitp, hit, sizeof hit);
    return 1;
}

// 1.1: the collision height of a unit object (yards); 2, the server's default, when the
// pointer or the value is odd.
float collisionHeight(uint32_t obj) {
    uint32_t mv = obj && wow::isValidPtr(obj) ? rd<uint32_t>(obj + addr::UNIT_MOVEMENT_OFFSET) : 0;
    float h = wow::isValidPtr(mv) ? rd<float>(mv + MOVEMENT_COLLISION_HEIGHT) : 0.0f;
    return h > 0.5f && h < 30.0f ? h : losradii::DEFAULT_HEIGHT; // NaN fails both
}

// Rays of the ground shapes, remembered (groundcache_core.h): a shape fitted again a
// yard further casts rays only for the cells it did not cover yet. Main thread only.
groundcache::Cache g_ground;
// 0.9.64: rays cast in a frame stop at g_ray_deadline (QPC ticks; 0 = no limit). After
// it, a ray the cache cannot answer is refused (g_ray_refused) and the fit that asked is
// made again on a later frame, the rays it cast so far answered by the cache.
int64_t g_ray_deadline;
bool g_ray_refused;
bool cachedGroundRay(float x, float y, float top, float bottom, float *z) {
    bool may = !g_ray_deadline || timing::now() < g_ray_deadline;
    return g_ground.ray(x, y, top, bottom, z, GetTickCount(), &groundRay, may, &g_ray_refused);
}

// 1.1: the rays under the edges' vertices (ringmodel::drapeMeshEdges), in a cache of their
// own: off the grid, a shape fitted at a new spot asks new ones, which would push the grid's
// cells out of g_ground. Same budget.
groundcache::Cache g_edge_ground;
bool cachedEdgeRay(float x, float y, float top, float bottom, float *z) {
    bool may = !g_ray_deadline || timing::now() < g_ray_deadline;
    return g_edge_ground.ray(x, y, top, bottom, z, GetTickCount(), &groundRay, may, &g_ray_refused);
}

// 1.1: line of sight radii of the ground shapes with `los` (losradii_core.h). Main thread only.
losradii::Cache g_los;
int g_los_logged;
constexpr int LOG_LOS = 20; // first computations logged

// A line of sight ray within the frame's ray budget (g_ray_deadline, as the ground rays).
// A segment worldIntersect refuses (never for a ground shape: under 150 yards) is clear.
losradii::RayResult losRay(const float *s, const float *e, uint32_t flags, float *frac) {
    if (g_ray_deadline && timing::now() >= g_ray_deadline) {
        g_ray_refused = true;
        return losradii::REFUSED;
    }
    int r = worldIntersect(s, e, flags, frac);
    return r == 1 ? losradii::HIT : losradii::CLEAR;
}

// 1.2: what tells a ground shape's fits apart: its file name, and its icon's key ("" without).
void shapeKey(char *out, size_t n, const ringmodel::ShapeSpec &s) {
    shapePath(out, n, s);
    const size_t k = strlen(out);
    shapepath::iconKey(out + k, n - k, s);
}

// 0.9.64: flat meshes of the ground shapes (before draping), by spec and sample step:
// a refit or a ring of the same size and colour reuses one. Main thread only.
struct FlatMesh {
    char key[120];
    float step;
    ringmodel::Mesh mesh;
    uint32_t used;
};
constexpr size_t FLAT_MAX = 64;
std::vector<FlatMesh> g_flat;
uint32_t g_flat_clock;
uint64_t g_flat_hits, g_flat_built;
// The reference is valid until the next call.
const ringmodel::Mesh &flatMesh(const ringmodel::ShapeSpec &s, float step) {
    char key[120];
    shapeKey(key, sizeof key, s);
    for (FlatMesh &f : g_flat)
        if (f.step == step && strcmp(f.key, key) == 0) {
            f.used = ++g_flat_clock;
            g_flat_hits++;
            return f.mesh;
        }
    FlatMesh *slot;
    if (g_flat.size() < FLAT_MAX) {
        g_flat.emplace_back();
        slot = &g_flat.back();
    } else {
        slot = &g_flat[0];
        for (FlatMesh &f : g_flat)
            if (f.used < slot->used) slot = &f;
    }
    snprintf(slot->key, sizeof slot->key, "%s", key);
    slot->step = step;
    slot->mesh = ringmodel::shapeMesh(s, step);
    slot->used = ++g_flat_clock;
    g_flat_built++;
    return slot->mesh;
}

// --- Models -------------------------------------------------------------------------------

struct Model {
    int id; // 0: free slot
    char path[96];
    Vec3 pos;
    float facing;
    uint64_t attach;
    bool follow_facing; // attached: turn with the unit
    float z_offset;
    uint32_t map;
    void *entity;
    uint32_t retry_at; // GetTickCount: no new entity before (after repeated culls)
    uint8_t culls;     // culled by the game in a row (reset when an entity survives a check)
    int16_t addon;     // 0.9.58: owner in g_pool, -1 none
    uint32_t culls_total; // 0.9.58: culled by the game since it was spawned
    // DP_AttachGroundShape: a ground shape on a unit, fitted again as it moves. Between
    // two fits the entity follows the unit (and turns with it); the mesh was fitted
    // around drape_at with drape_facing baked in.
    // 0.9.64: fits are made in the world update within a per-frame budget. Until the
    // first one (fitted false) the slot shows the flat shape (DPRingS_, facing not
    // baked: drape_facing is the facing to show). A fit laying the same heights as the
    // last (fit_key) keeps its file and entity: drape_facing stays the baked one, and
    // drape_at / fit_facing (where and how the unit stood at the last fit) move on.
    bool drape;
    bool fitted;    // the slot's file is a fit (else the flat shape)
    bool force_fit; // DP_UpdateGroundShape: fit at once, even unmoved and with the same heights
    ringmodel::ShapeSpec spec;
    Vec3 drape_at;
    float drape_facing;
    float fit_facing;
    uint64_t fit_key;    // ringmodel::heightKey of the fit in use
    // 1.1: the fit in use has its edges laid on the ground under each vertex (ringmodel::
    // drapeMeshEdges); an attached shape's fits on the move do not (still_at, still_since:
    // where and since when its unit stands), and it is fitted again once it stands still.
    bool fit_edges;
    Vec3 still_at;
    uint32_t still_since;
    uint32_t drape_next; // GetTickCount: no new fit before
    uint8_t pend;        // 1.1: fits cut short in a row by the ray budget (fitsched::PENDING_TURNS)
    uint16_t drape_ms;   // at least this long between two fits
    float drape_move;    // yards moved before a new fit
    float los_eye, los_to; // 1.1: the line of sight heights of the fit in use (spec.los)
    // 1.2: a spell icon (DP_SpawnIcon, DP_AttachIcon). pos is where it is drawn; `at` the
    // point it was given (POINT); on a target, `attach` is its GUID, looked up every frame.
    bool icon;
    worldicon::Anchor anchor;
    uint32_t expire_at; // GetTickCount, 0: never
    worldicon::Spec ispec;
    Vec3 at;
    worldicon::Follow follow;
};

// Bounds on the per-frame work (0.9.29). Creating an entity loads its model
// (a ground shape: ~60 KB of mesh, new GPU buffers) inside the world update.
// At most CREATES_PER_FRAME per frame; the others wait for the next frames.
// A model the game culls again and again (out of range) is respawned at
// once the first time, then after 1, 2, 4, 8, 16 s.
constexpr int CREATES_PER_FRAME = fitsched::CREATES_PER_FRAME;
// Attached ground shapes: at most REFITS_PER_FRAME new fits a frame (each counts as a
// creation too), none once the update has taken REFIT_BUDGET_MS. A replaced file is
// no longer asked for by anything: freed after REFIT_GRACE_MS (the game reads it when
// it creates the entity, synchronously or just after).
// 0.9.64: and rays are cast for at most GROUND_RAY_MS a frame (a fit that needs more
// goes on next frame, from the ground cache); the shapes waiting longest go first.
// 1.1 (drapeVersion 3, fitsched_core.h): the fits always have GROUND_RAY_MS from their own
// start, more within REFIT_BUDGET_MS of the update's; shapes never fitted go first.
constexpr int REFITS_PER_FRAME = fitsched::FITS_PER_FRAME;
constexpr double REFIT_BUDGET_MS = fitsched::REFIT_BUDGET_MS;
constexpr double GROUND_RAY_MS = fitsched::GROUND_RAY_MS;
constexpr uint32_t REFIT_FAIL_MS = 1000;
constexpr uint32_t REFIT_GRACE_MS = 2000;
constexpr float REFIT_TURN = 8.0f * 3.14159265f / 180.0f; // radians turned before a new fit
constexpr float REFIT_RISE = 1.0f;                         // yards up or down before a new fit
// 1.1: a unit that moved less than EDGE_STILL_MOVE in EDGE_STILL_MS stands still: its ground
// shape's fit lays the edges on the ground under each vertex (ringmodel::drapeMeshEdges:
// ~270 rays more for a ring, new at each spot, so not on the move).
constexpr float EDGE_STILL_MOVE = 0.1f;
constexpr uint32_t EDGE_STILL_MS = 250;
// DP_GetModelStats().drapeVersion: 2 since the edges are laid on the ground under each
// vertex and spec.lift exists (11 Dec 2026; absent before); 3 since the fits are no longer
// starved by the update's work before them and shapes never fitted go first (fitsched_core.h,
// 11 Dec 2026: 17 of Garr's 22 rings never fitted).
constexpr int DRAPE_VERSION = 3;
constexpr uint8_t CULLS_MAX = 6;
constexpr double SLOW_UPDATE_MS = 20.0; // logged (at most every 10 s)

struct UpdateStats {
    uint64_t created = 0, respawned = 0, deferred = 0, culled = 0, refits = 0, refit_misses = 0;
    // 0.9.64: fits that kept their file (same heights), fits cut short by the frame's
    // ray budget, DP_UpdateGroundShape changes.
    uint64_t refits_same = 0, fits_pending = 0, updates = 0;
    // 1.1 (drapeVersion 3): fits cut short PENDING_TURNS times in a row, sent behind the others.
    uint64_t fits_yielded = 0;
    // 1.1 merge: fits cut, cuts alone that made a new file or found the same, shapes marked
    // to cut again, time spent cutting (ms).
    uint64_t merge_cuts = 0, merge_recuts = 0, merge_same = 0;
    uint64_t merge_whole = 0; // cuts not safe to draw (ringmodel::fileSafe): the shape drawn whole
    uint64_t shape_icons_missing = 0; // 1.2: ground shape specs whose icon the game does not have
    uint64_t merge_fades = 0; // 1.1: cuts whose fill fades from the group's outline (spec.fadeIn)
    double merge_ms = 0;
    uint32_t slow = 0;
    double last_ms = 0, max_ms = 0;
    // 1.1: the update's time before its fits (the last frame with fits waiting), and its worst.
    double pre_fit_ms = 0, pre_fit_max_ms = 0;
} g_ustats;
uint32_t g_last_slow_log;
Model g_models[MAX_MODELS];
// Slots at g_models_end and after are free (spawn raises it, freeModel trims it):
// the per-frame loops and id lookups skip the unused tail of the 512 slots.
int g_models_end;
struct UsedSlots {
    Model *begin() const { return g_models; }
    Model *end() const { return g_models + g_models_end; }
};
inline UsedSlots usedSlots() { return {}; }
int g_next_id = 1;
modelpool::Pool g_pool; // 0.9.58
uint32_t g_refusal_logged[modelpool::R_COUNT]; // GetTickCount of the last log, per reason
uint32_t g_last_zombie;

// --- 1.1: merged ground shapes (spec.merge, shapemerge_core.h) ------------------------------
// The group's bookkeeping, by slot (shapemerge_group.h): what a merged shape needs to be cut
// again without a new fit, what the others of its group last heard of it, who is to be cut
// again. g_group.list holds the slots of the merged ground shapes, so nothing here runs for
// the others (an empty list: one test a frame).
shapemerge::Seen seenOf(int slot);
shapemerge::Group g_group(MAX_MODELS, &seenOf);
// A merged fit's cut, kept by fitShape until refit takes the fit.
ringmodel::Mesh g_cut_mesh;
ringmodel::Outline g_cut_outline;
uint64_t g_cut_base;
// Cuts alone (no fit) a frame, after the fits: the first always, the second within the
// update's budgets (REFITS_PER_FRAME with the fits, CREATES_PER_FRAME, REFIT_BUDGET_MS).
constexpr int MERGE_RECUTS_PER_FRAME = 2;
// DP_GetModelStats().mergeVersion: 2 since cuts alone have their own queue (11 Dec 2026),
// so an addon can tell a DLL with that fix (absent before).
constexpr int MERGE_VERSION = 2;
// DP_GetModelStats().fadeVersion: 1 since spec.fadeIn (the fade from the contour, and merged
// from the group's outline: shapemerge::fadeFill), so an addon can tell a DLL that reads it.
constexpr int FADE_VERSION = 1;
constexpr uint64_t MERGE_KEY_MIX = 0xC2B2AE3D27D4EB4Full;

inline int slotOf(const Model &m) { return (int)(&m - g_models); }
// The point a ground shape is drawn around now (its unit's, or where it was spawned).
inline Vec3 groundPoint(const Model &m) { return Vec3{m.pos.x, m.pos.y, m.pos.z - m.z_offset}; }
// The facing it is drawn with: the entity's, plus the one baked in its fit.
inline float shownFacing(const Model &m) { return m.facing + (m.fitted ? m.drape_facing : 0.0f); }

// A merged shape as its group sees it now: as drawn.
shapemerge::Seen seenOf(int slot) {
    const Model &m = g_models[slot];
    shapemerge::Seen s;
    s.id = m.id && m.drape ? m.id : 0;
    s.group = m.spec.merge, s.addon = m.addon, s.map = (int)m.map;
    const Vec3 p = groundPoint(m);
    s.x = p.x, s.y = p.y, s.z = p.z;
    s.turn = shownFacing(m);
    s.spec = &m.spec;
    s.fitted = m.fitted;
    return s;
}

// The shapes of a's group whose areas may meet a's drawn at (x, y): as they are drawn now.
void othersOf(const Model &a, float x, float y, std::vector<shapemerge::Other> &out) {
    g_group.others(slotOf(a), x, y, out);
}
// m leaves its group (removed, or a new spec without it or with another group): before its
// model changes. The shapes its area reached are cut again.
void mergeLeave(Model &m) { g_group.leave(slotOf(m)); }
// m joins its spec's group (a spawn, or a new spec with a group).
void mergeJoin(Model &m) { g_group.join(slotOf(m)); }

void setPosition(void *e, float *pos, float facing);

// 0.9.30: creation snaps the position to the terrain grid (the world markers have
// re-applied it since WeirdUtils); a model that never moves afterwards (spawned at a
// spot, ground shapes) was drawn up to a grid cell away. Re-apply the exact position,
// from a copy: the creation may change the array it is given.
void *createEntity(const char *path, float *pos, float facing) {
    const int64_t ft = fstats::begin(); // 0.9.64: frame counter modelCreate
    float exact[3] = {pos[0], pos[1], pos[2]};
    uint32_t r = fn<uint32_t(__fastcall *)(const char *, float *, float, uint32_t, uint32_t, uint32_t, uint32_t)>(
        FN_CREATE_ENTITY_INSTANCE)(path, pos, facing, 0, 1, 0, 0);
    if (r) setPosition((void *)(uintptr_t)r, exact, facing);
    fstats::end(fstats::MODEL_CREATE, ft);
    return (void *)(uintptr_t)r;
}
void cleanupEntity(void *e) { fn<void(__fastcall *)(void *)>(FN_CLEANUP_ENTITY)(e); }
void setPosition(void *e, float *pos, float facing) {
    fn<void(__fastcall *)(void *, float *, float)>(FN_SET_UNIT_POSITION)(e, pos, facing);
}

void dropEntity(Model &m) {
    if (m.entity) cleanupEntity(m.entity);
    m.entity = nullptr;
}
void freeFile(EmbeddedFile *f) {
    if (!f) return;
    free((void *)f->data);
    free((void *)f->path);
    free(f);
}

// Files made for a slot and freed with it: ground shapes, and (1.2) icons.
bool keptPath(const char *path) {
    return startsWithNoCase(path, DRAPED_PREFIX) || startsWithNoCase(path, worldicon::PREFIX);
}

// A model slot starts (+1) or stops (-1) using `path`: counts ground shape files.
void drapedRef(const char *path, int delta, uint32_t grace = DRAPED_GRACE_MS) {
    if (!keptPath(path)) return;
    EnterCriticalSection(&g_files_lock);
    for (Draped &d : g_draped)
        if (equalsNoCase(path, d.path.c_str())) {
            d.refs += delta;
            if (d.refs <= 0) d.refs = 0, d.free_at = GetTickCount() + grace;
            break;
        }
    LeaveCriticalSection(&g_files_lock);
}

// Frees the unused ground shape files whose grace time is over; with `force`,
// also the oldest unused one when none is due (the cache is full).
void reapDraped(bool force) {
    uint32_t now = GetTickCount();
    EnterCriticalSection(&g_files_lock);
    int oldest = -1;
    for (size_t i = 0; i < g_draped.size();) {
        Draped &d = g_draped[i];
        if (d.refs == 0 && (int32_t)(now - d.free_at) >= 0) {
            freeFile(d.file);
            g_draped.erase(g_draped.begin() + i);
            g_draped_freed++;
            force = false;
            continue;
        }
        if (d.refs == 0 && (oldest < 0 || (int32_t)(d.free_at - g_draped[oldest].free_at) < 0)) oldest = (int)i;
        i++;
    }
    if (force && oldest >= 0) {
        freeFile(g_draped[oldest].file);
        g_draped.erase(g_draped.begin() + oldest);
        g_draped_freed++;
    }
    LeaveCriticalSection(&g_files_lock);
}

void freeModel(Model &m) {
    dropEntity(m);
    if (m.id && m.drape && m.spec.merge) mergeLeave(m); // 1.1: its group's shapes nearby are cut again
    if (m.id) drapedRef(m.path, -1), g_pool.removed(m.addon);
    m.id = 0;
    while (g_models_end > 0 && !g_models[g_models_end - 1].id) g_models_end--;
}
void destroyEntities() {
    for (Model &m : usedSlots())
        if (m.id) dropEntity(m);
}
void removeAll() {
    for (Model &m : usedSlots())
        if (m.id) freeModel(m);
}

Model *findModel(int id) {
    if (id <= 0) return nullptr;
    for (Model &m : usedSlots())
        if (m.id == id) return &m;
    return nullptr;
}

// "0x" GUID strings (SuperWoW style) or unit tokens.
uint64_t resolveUnit(const char *unit) {
    return unitarg::resolve(unit, [](const char *t) { return wow::unitGUID(t); });
}

facing::MoveTracker g_moves;

// The unit's target as a position, if it is another unit the client knows.
bool targetPosition(uint32_t obj, uint64_t self, Vec3 *out) {
    uint32_t d = wow::getDescriptor(obj);
    if (!wow::isValidPtr(d)) return false;
    uint64_t t = rd<uint64_t>(d + DESC_UNIT_TARGET);
    if (!t || t == self) return false;
    uint32_t to = wow::getObjectByGUID(t);
    if (!to) return false;
    uint32_t type = rd<uint32_t>(to + addr::OBJECT_TYPE_OFFSET);
    if (type != TYPE_UNIT && type != 4) return false;
    *out = wow::getUnitPosition(to);
    return out->x != 0 || out->y != 0;
}

// facing: the facing the unit shows (facing_core.h): for an NPC standing still
// with a target, the direction toward it; else the movement facing.
bool unitPosition(uint64_t guid, Vec3 *out, float *facing = nullptr, float *bounding = nullptr) {
    uint32_t obj = wow::getObjectByGUID(guid);
    if (!obj) return false;
    uint32_t type = rd<uint32_t>(obj + addr::OBJECT_TYPE_OFFSET);
    if (type != TYPE_UNIT && type != 4 /* player */) return false;
    *out = wow::getUnitPosition(obj);
    if (facing) {
        uint32_t mv = rd<uint32_t>(obj + addr::UNIT_MOVEMENT_OFFSET);
        float move_facing = mv >= 0x10000 ? rd<float>(mv + MOVEMENT_FACING) : 0.0f;
        *facing = move_facing;
        if (type == TYPE_UNIT) {
            bool moving = g_moves.moving(guid, out->x, out->y, GetTickCount());
            Vec3 t;
            bool has_target = !moving && targetPosition(obj, guid, &t);
            *facing = facing::shown(true, moving, has_target, out->x, out->y, has_target ? t.x : 0,
                                    has_target ? t.y : 0, move_facing);
        }
    }
    if (bounding) {
        uint32_t d = wow::getDescriptor(obj);
        *bounding = wow::isValidPtr(d) ? rd<float>(d + addr::DESC_UNIT_BOUNDING_RADIUS) : 0.0f;
    }
    return out->x != 0 || out->y != 0 || out->z != 0;
}

// The GUID of the unit (token or GUID string) at Lua argument i, 0 if none: what
// DP_UnitWorldPosition and DP_GetNearbyCreatures(range, unit) read.
uint64_t argUnit(lua_State L, int i) { return lua::isstring(L, i) ? resolveUnit(lua::tostring(L, i)) : 0; }

// A fit of a ground shape (fitShape): a file to use, the heights of the file in use, or
// not now (the frame's rays are spent: again next frame), or no room for a file.
enum FitResult { FIT_NEW, FIT_SAME, FIT_PENDING, FIT_FULL };
FitResult fitShape(const ringmodel::ShapeSpec &s, Vec3 p, float facing, uint64_t same, uint64_t *key, char *path,
                   size_t n, float eye = 0, float to = 0, const Model *merged = nullptr, bool edges = true);
bool storeFile(const ringmodel::ShapeSpec &s, const ringmodel::Mesh &mesh, const char *key, bool lookup,
               char *path_out, size_t path_n, size_t *bytes_out = nullptr);

// 1.1: the eye and target heights of a ground shape with `los`: the spec's, else the
// unit's collision height (2 for one spawned at a spot) and the local player's.
void losHeights(const Model &m, float *eye, float *to) {
    *eye = m.spec.losFrom > 0 ? m.spec.losFrom : losradii::DEFAULT_HEIGHT;
    if (m.spec.losFrom <= 0 && m.attach)
        if (uint32_t o = wow::getObjectByGUID(m.attach)) *eye = collisionHeight(o);
    *to = m.spec.losTo > 0 ? m.spec.losTo : collisionHeight(wow::getLocalPlayer());
}

// A fitted ground shape with `los` whose heights changed (a mount, a shapeshift): fit again.
bool losHeightsChanged(const Model &m) {
    if (!m.spec.los || !m.fitted) return false;
    float eye, to;
    losHeights(m, &eye, &to);
    return fabsf(eye - m.los_eye) >= 0.1f || fabsf(to - m.los_to) >= 0.1f;
}

double msSince(int64_t t0) { return timing::msSince(t0); }

// An attached ground shape moved, rose or turned enough since its last fit.
bool needsRefit(const Model &m, Vec3 p, float facing) {
    float dx = p.x - m.drape_at.x, dy = p.y - m.drape_at.y;
    return dx * dx + dy * dy >= m.drape_move * m.drape_move || fabsf(p.z - m.drape_at.z) >= REFIT_RISE ||
           fabsf(remainderf(facing - m.fit_facing, 6.2831853f)) >= REFIT_TURN;
}

// 1.1: an attached ground shape fitted on the move whose unit now stands still: fitted
// again with its edges on the ground (the grid's rays from the cache).
bool edgesDue(const Model &m, uint32_t now) {
    return m.attach && m.fitted && !m.fit_edges && (int32_t)(now - m.still_since) >= (int32_t)EDGE_STILL_MS;
}
// drapeVersion 3: an attached shape's first fit is the grid's only (quick: shown flat until
// then), its edges come with the fit once its unit stands still (edgesDue).
bool fitEdges(const Model &m, uint32_t now) {
    return fitsched::edges(m.attach != 0, m.fitted, (int32_t)(now - m.still_since) >= (int32_t)EDGE_STILL_MS);
}

// The facing to give the entity: the facing to show less the one baked in the fit.
inline float entityFacing(const Model &m, float want) { return want - (m.fitted ? m.drape_facing : 0.0f); }

// Fits a ground shape (again) at p: a new file (most rays from the ground cache), a new
// entity made before the old one goes, so it never blinks out; or (0.9.64) the file in
// use when the heights are the same. False when nothing changed: the frame's rays are
// spent (the fit goes on next frame), no room for a file, or the entity was not made.
// The old fit (or the flat shape) stays and keeps following the unit.
bool refit(Model &m, Vec3 p, float facing, uint32_t now) {
    uint64_t key = 0;
    char path[sizeof m.path];
    float eye = 0, to = 0;
    if (m.spec.los) losHeights(m, &eye, &to);
    const bool merged = m.spec.merge != 0, edges = fitEdges(m, now);
    FitResult r = fitShape(m.spec, p, facing, m.fitted && !m.force_fit ? m.fit_key : 0, &key, path, sizeof path, eye, to,
                           merged ? &m : nullptr, edges);
    if (r == FIT_PENDING) { // drape_next unchanged: next frame, its rays so far from the cache
        g_ustats.fits_pending++;
        // 1.1: cut short PENDING_TURNS times in a row: behind the shapes waiting since before now.
        if (++m.pend >= fitsched::PENDING_TURNS) m.pend = 0, m.drape_next = now, g_ustats.fits_yielded++;
        return false;
    }
    m.pend = 0;
    // A failed fit (no room for a file, entity refused) is not tried again for a second.
    const uint32_t retry = now + (m.drape_ms > REFIT_FAIL_MS ? m.drape_ms : REFIT_FAIL_MS);
    m.drape_next = now + m.drape_ms;
    if (r == FIT_FULL) return m.drape_next = retry, g_ustats.refit_misses++, false;
    if (r == FIT_NEW && !equalsNoCase(path, m.path)) {
        if (m.entity) {
            float pos[3] = {p.x, p.y, p.z + m.z_offset};
            void *e = createEntity(path, pos, 0.0f);
            if (!e) return m.drape_next = retry, g_ustats.refit_misses++, false; // the unused file goes after its grace time
            dropEntity(m);
            m.entity = e;
            g_ustats.created++;
        } // else: no entity now (culled, waiting): made from the new path by tick()
        drapedRef(path, +1);
        drapedRef(m.path, -1, REFIT_GRACE_MS);
        strcpy(m.path, path);
    }
    if (r == FIT_NEW) {
        m.drape_facing = facing;
        m.fit_key = key;
        m.fitted = true;
        g_ustats.refits++;
    } else {
        g_ustats.refits_same++; // the file in use lays the same heights: drape_facing stays its own
    }
    m.drape_at = p;
    m.fit_facing = facing;
    m.force_fit = false;
    m.fit_edges = edges;
    m.los_eye = eye, m.los_to = to;
    if (merged) { // 1.1: the cut is fresh; a new fit keeps its mesh before the cut, for a cut alone
        m.facing = m.attach ? entityFacing(m, facing) : 0.0f; // as tick sets it next: the group sees it so
        g_group.fitted(slotOf(m), r == FIT_NEW ? &g_cut_mesh : nullptr, &g_cut_outline, g_cut_base);
    }
    return true;
}

// 1.1: a cut the game could not draw (ringmodel::fileSafe), so the shape is drawn whole:
// counted (mergeWhole) and the first 10 logged.
void mergeWhole(const char *what, const ringmodel::Mesh &uncut) {
    if (g_ustats.merge_whole++ < 10)
        log_write("models: merged shape %s: its cut is not a model the game can draw, drawn whole (%u vertices, "
                  "%u indices before the cut)",
                  what, (unsigned)uncut.v.size(), (unsigned)uncut.t.size());
}

// 1.1: a merged shape cut again without a new fit: a shape of its group near it moved,
// changed, came or went. Its fit's mesh before the cut (no ray), cut against the group as
// drawn now; a new file only when the cut differs. False when nothing was made (no file
// room, entity refused: it waits, tried again REFIT_FAIL_MS later). Its fits' timing
// (drape_next) is not touched.
bool recut(Model &m, Vec3 p, uint32_t now) {
    shapemerge::Group::Slot &st = g_group.s[slotOf(m)];
    st.dirty = false;
    if (!m.fitted) return false;                             // shown flat: its first fit cuts it
    if (st.mesh.v.empty()) return m.force_fit = true, false; // fitted before it joined: a fit cuts it
    const int64_t t0 = timing::now();
    static ringmodel::Mesh mesh; // reused: no allocation a cut
    static std::vector<shapemerge::Other> others;
    shapemerge::copyMesh(mesh, st.mesh);
    othersOf(m, p.x, p.y, others);
    shapemerge::Result cut = shapemerge::applySafe(mesh, st.mesh, p.x, p.y, p.z, m.facing, m.drape_facing, others,
                                                   &m.spec, m.spec.los ? &st.outline : nullptr);
    if (ringmodel::hasFadeIn(m.spec) && !others.empty()) g_ustats.merge_fades++;
    if (cut.whole) mergeWhole(m.path, mesh);
    const uint64_t key = st.base ^ cut.hash * MERGE_KEY_MIX;
    if (key == m.fit_key) {
        g_ustats.merge_same++;
        g_ustats.merge_ms += msSince(t0);
        g_group.cutMade(slotOf(m));
        return true;
    }
    char kstr[200], path[sizeof m.path];
    shapeKey(kstr, sizeof kstr, m.spec);
    size_t kl = strlen(kstr);
    snprintf(kstr + kl, sizeof kstr - kl, "@%.1f,%.1f,%.1f,%.2f#%.1f,%.1f|M%016llX", (double)m.drape_at.x,
             (double)m.drape_at.y, (double)m.drape_at.z, (double)m.drape_facing, (double)m.los_eye, (double)m.los_to,
             (unsigned long long)key);
    bool made = storeFile(m.spec, mesh, kstr, true, path, sizeof path);
    g_ustats.merge_ms += msSince(t0);
    const uint32_t retry = now + REFIT_FAIL_MS;
    if (!made) return g_group.cutFailed(slotOf(m), retry), g_ustats.refit_misses++, false;
    if (!equalsNoCase(path, m.path)) {
        if (m.entity) {
            float pos[3] = {p.x, p.y, p.z + m.z_offset};
            void *e = createEntity(path, pos, m.facing);
            if (!e) return g_group.cutFailed(slotOf(m), retry), g_ustats.refit_misses++, false;
            dropEntity(m);
            m.entity = e;
            g_ustats.created++;
        }
        drapedRef(path, +1);
        drapedRef(m.path, -1, REFIT_GRACE_MS);
        strcpy(m.path, path);
    }
    m.fit_key = key;
    g_ustats.merge_recuts++;
    g_group.cutMade(slotOf(m));
    return true;
}

// --- Spell icons (1.2, worldicon_core.h) ------------------------------------------------

constexpr int ICON_VERSION = 1;       // DP_GetModelStats().iconVersion
constexpr int SHAPE_ICON_VERSION = 1; // DP_GetModelStats().shapeIconVersion: spec.icon of the ground shapes
constexpr uintptr_t DESC_UNIT_HEALTH = 0x16 * 4;
constexpr uintptr_t VT_GET_POSITION = 0x14;  // CGObject_C: __thiscall(obj, out*) -> out, ret 4 (a boat's passengers too)
constexpr uintptr_t OBJ_MODEL = 0xD8;        // CM2Model *, 0 for an object drawn as a building (WMO)
constexpr uintptr_t OBJ_DRAWN_SCALE = 0x90;  // float: the object's scale as drawn
constexpr uintptr_t OBJ_MODEL_TOP = 0xD4;    // float: highest z of the model's box (copied at +0xC0 by 0x5F7910)
constexpr uintptr_t OBJ_MODEL_HEIGHT = 0xBC; // float: its height
constexpr uintptr_t M2_LOADED = 0x10, M2_SCENE = 0x2C, M2_SHARED = 0x30, M2_STAMP = 0x40;
constexpr uintptr_t M2_SHARED_FILE = 0x130, M2_SCENE_FRAME = 0x10;
constexpr uintptr_t M2_ATTACHMENTS = 0x104; // in the file: count, offset (pointer once loaded), then the lookup's
constexpr uint32_t ATTACH_NAME = 18, ATTACH_NAME_MOUNTED = 29;
constexpr uintptr_t DESC_UNIT_MOUNT_DISPLAY = 0x1FC; // from the unit's own fields (obj + 0x110), > 0: mounted
// The point the client hangs a unit's name on: __thiscall(unit, out*) -> out, ret 4.
// attachment 18 (29 mounted) of its model in this frame's pose, else position + 1.25 x height.
constexpr uintptr_t FN_UNIT_NAME_POSITION = 0x608640;
const uint8_t k_name_position[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0x56, 0x8B, 0xF1, 0x8B, 0x86, 0x10, 0x01, 0x00, 0x00};
constexpr uintptr_t PTR_WORLD_FRAME = 0x00B4B2BC, WF_CAMERA = 0x65B8, CAMERA_POS = 0x08; // as worldmarkers.cpp

bool finitePoint(const Vec3 &p) {
    return isfinite(p.x) && isfinite(p.y) && isfinite(p.z) && fabsf(p.x) < 40000 && fabsf(p.y) < 40000 && fabsf(p.z) < 40000;
}

bool objectPosition(uint32_t obj, Vec3 *out) {
    const uint32_t vt = rd<uint32_t>(obj), f = wow::isValidPtr(vt) ? rd<uint32_t>(vt + VT_GET_POSITION) : 0;
    if (!wow::isValidPtr(f)) return false;
    Vec3 p = {0, 0, 0};
    fn<void *(__fastcall *)(uint32_t, int, Vec3 *)>(f)(obj, 0, &p);
    *out = p;
    return finitePoint(p) && (p.x != 0 || p.y != 0 || p.z != 0);
}

// The unit or game object an icon can stand on, and which of the two.
bool iconTarget(uint64_t guid, worldicon::Anchor *a) {
    const uint32_t obj = wow::getObjectByGUID(guid);
    if (!obj) return false;
    const uint32_t type = rd<uint32_t>(obj + addr::OBJECT_TYPE_OFFSET);
    if (type != TYPE_UNIT && type != 4 /* player */ && type != TYPE_GAMEOBJECT) return false;
    *a = type == TYPE_GAMEOBJECT ? worldicon::OBJECT : worldicon::UNIT;
    Vec3 p;
    return objectPosition(obj, &p);
}

// The unit's name point relative to p, its position: the client's, only when its model was
// posed for the last frame (asked otherwise, 0x608640 would pose it now, for the old
// camera); else from the model at rest. *live: the client's.
bool nameOffset(uint32_t obj, const Vec3 &p, float *o, bool *live) {
    static int ok = -1;
    if (ok < 0) {
        ok = memcmp((const void *)FN_UNIT_NAME_POSITION, k_name_position, sizeof k_name_position) == 0;
        if (!ok) LOG("models: 0x608640 has unexpected bytes: icons over units use the models at rest");
    }
    *live = false;
    const uint32_t model = rd<uint32_t>(obj + OBJ_MODEL);
    const bool loaded = wow::isValidPtr(model) && rd<uint32_t>(model + M2_LOADED) != 0;
    const uint32_t scene = loaded ? rd<uint32_t>(model + M2_SCENE) : 0;
    if (ok && wow::isValidPtr(scene) && rd<uint32_t>(model + M2_STAMP) == rd<uint32_t>(scene + M2_SCENE_FRAME)) {
        Vec3 n = {0, 0, 0};
        fn<void *(__fastcall *)(uint32_t, int, Vec3 *)>(FN_UNIT_NAME_POSITION)(obj, 0, &n);
        o[0] = n.x - p.x, o[1] = n.y - p.y, o[2] = n.z - p.z;
        if (worldicon::sane(o)) return *live = true;
    }
    if (!loaded) return false;
    const float scale = rd<float>(obj + OBJ_DRAWN_SCALE);
    o[0] = o[1] = 0;
    o[2] = scale * rd<float>(obj + OBJ_MODEL_HEIGHT) * 1.25f; // a model without the attachment: as the client
    const uint32_t shared = rd<uint32_t>(model + M2_SHARED), file = wow::isValidPtr(shared) ? rd<uint32_t>(shared + M2_SHARED_FILE) : 0;
    const uint32_t fields = rd<uint32_t>(obj + addr::UNIT_DESCRIPTOR_OFFSET);
    if (wow::isValidPtr(file)) {
        const uint32_t id = wow::isValidPtr(fields) && rd<int32_t>(fields + DESC_UNIT_MOUNT_DISPLAY) > 0 ? ATTACH_NAME_MOUNTED : ATTACH_NAME;
        const uint32_t n = rd<uint32_t>(file + M2_ATTACHMENTS), at = rd<uint32_t>(file + M2_ATTACHMENTS + 4);
        const uint32_t nl = rd<uint32_t>(file + M2_ATTACHMENTS + 8), look = rd<uint32_t>(file + M2_ATTACHMENTS + 12);
        const uint32_t i = id < nl && wow::isValidPtr(look) ? rd<uint16_t>(look + 2 * id) : 0xFFFF;
        if (i < n && wow::isValidPtr(at)) o[2] = scale * rd<float>(at + 48 * i + 8 + 8); // 48 bytes: id, bone, position
    }
    return worldicon::sane(o);
}

float cameraDistance(const Vec3 &p) {
    const uint32_t wf = rd<uint32_t>(PTR_WORLD_FRAME), cam = wow::isValidPtr(wf) ? rd<uint32_t>(wf + WF_CAMERA) : 0;
    if (!wow::isValidPtr(cam)) return 0;
    const float dx = rd<float>(cam + CAMERA_POS) - p.x, dy = rd<float>(cam + CAMERA_POS + 4) - p.y,
                dz = rd<float>(cam + CAMERA_POS + 8) - p.z;
    const float d = sqrtf(dx * dx + dy * dy + dz * dz);
    return isfinite(d) ? d : 0;
}
// 1.2: an iconFace icon of a ground shape at p, drawn turned by `facing`: its top away from the
// camera, once (a spawn, an update).
void faceIcon(ringmodel::ShapeSpec &s, const Vec3 &p, float facing) {
    if (!ringmodel::hasIcon(s) || !s.iconFace) return;
    const uint32_t wf = rd<uint32_t>(PTR_WORLD_FRAME), cam = wow::isValidPtr(wf) ? rd<uint32_t>(wf + WF_CAMERA) : 0;
    const bool ok = wow::isValidPtr(cam);
    s.iconTurn = shapepath::faceTurn(s, ok ? p.x - rd<float>(cam + CAMERA_POS) : 0, ok ? p.y - rd<float>(cam + CAMERA_POS + 4) : 0, facing);
}
float iconBottom(const Model &m, const Vec3 &p) {
    return worldicon::bottom(m.ispec, m.anchor, m.anchor == worldicon::UNIT ? cameraDistance(p) : 0);
}

// m.pos, where the icon is drawn, from its anchor now; moved when it changed. False: the
// target is gone (or dead, with untilDeath). Nothing of the target is kept but its GUID.
bool placeIcon(Model &m, uint32_t now) {
    Vec3 p = m.at;
    if (m.attach) {
        const uint32_t obj = wow::getObjectByGUID(m.attach);
        if (!obj || !objectPosition(obj, &p)) return false;
        if (m.anchor == worldicon::UNIT) {
            const uint32_t d = wow::getDescriptor(obj);
            if (m.ispec.untilDeath && wow::isValidPtr(d) && rd<uint32_t>(d + DESC_UNIT_HEALTH) == 0) return false;
            float o[3];
            bool live;
            if (nameOffset(obj, p, o, &live)) m.follow.set(o, now, live);
            if (m.follow.state) p.x += m.follow.x, p.y += m.follow.y, p.z += m.follow.z;
            else p.z += losradii::DEFAULT_HEIGHT; // its model is still being read
        } else {
            const float o[3] = {0, 0, rd<float>(obj + OBJ_DRAWN_SCALE) * rd<float>(obj + OBJ_MODEL_TOP)};
            p.z += worldicon::sane(o) && o[2] > 0 ? o[2] : losradii::DEFAULT_HEIGHT;
        }
    }
    p.z += iconBottom(m, p);
    if (p.x == m.pos.x && p.y == m.pos.y && p.z == m.pos.z) return true;
    m.pos = p;
    float pos[3] = {p.x, p.y, p.z};
    if (m.entity && m.map == wow::getMapId()) setPosition(m.entity, pos, 0);
    return true;
}

void setIconTarget(Model &m, uint64_t guid, worldicon::Anchor a) {
    m.attach = guid;
    m.anchor = a;
    m.follow = worldicon::Follow{};
    m.map = wow::getMapId();
}

// A ground shape waiting for a fit this frame (tick).
struct FitWanted {
    Model *m;
    Vec3 p;
    float want;
};
std::vector<FitWanted> g_fit_wanted;

void tickModels();
void tick() {
    if (!wow::isInGame()) return;
    const int64_t ft = fstats::begin(); // 0.9.64: frame counter wuModels
    tickModels();
    fstats::end(fstats::WU_MODELS, ft);
}

void tickModels() {
    const int64_t t0 = timing::now();
    uint32_t now = GetTickCount();
    int created = 0, deferred = 0, refits = 0;
    if (now - g_last_zombie >= ZOMBIE_CHECK_INTERVAL_MS) {
        g_last_zombie = now;
        reapDraped(false); // 0.9.31: unused ground shape files past their grace time
        // Entities culled by the game drop to refcount 1: destroy, respawned below
        // (later and later when it keeps happening).
        for (Model &m : usedSlots()) {
            if (!m.id || !m.entity) continue;
            if (rd<uint16_t>((uintptr_t)m.entity + 0x0E) > 1) {
                m.culls = 0;
                continue;
            }
            dropEntity(m);
            g_ustats.culled++;
            m.culls_total++;
            if (m.culls < CULLS_MAX) m.culls++;
            m.retry_at = now + modelpool::respawnDelay(m.culls);
        }
    }
    uint32_t map = wow::getMapId();
    g_ground.setMap(map); // cached rays are per map
    g_los.setMap(map);
    g_fit_wanted.clear();
    for (Model &m : usedSlots()) {
        if (!m.id) continue;
        if (m.icon) { // 1.2
            if (worldicon::expired(m.expire_at, now) || !placeIcon(m, now)) {
                freeModel(m); // its time is over, or its target is gone (or dead: untilDeath)
                continue;
            }
            if (m.attach) m.map = map;
        }
        if (m.drape && !m.attach && m.map == map && // DP_SpawnGroundShape (1.1: and its line of sight heights)
            (!m.fitted || m.force_fit || ((int32_t)(now - m.drape_next) >= 0 && losHeightsChanged(m))))
            g_fit_wanted.push_back({&m, Vec3{m.pos.x, m.pos.y, m.pos.z - m.z_offset}, m.drape_facing});
        if (m.attach && !m.icon) {
            Vec3 p;
            float facing = m.facing;
            if (!unitPosition(m.attach, &p, &facing)) {
                freeModel(m); // the unit is gone
                continue;
            }
            if (m.drape) {
                // A fit at most every drape_ms, within the frame's budget (after this
                // loop); in between, the last fit follows the unit (moved, and turned by
                // the difference). An unmoved unit asks for nothing.
                float want = m.follow_facing ? facing : m.drape_facing;
                if (fabsf(p.x - m.still_at.x) >= EDGE_STILL_MOVE || fabsf(p.y - m.still_at.y) >= EDGE_STILL_MOVE ||
                    fabsf(p.z - m.still_at.z) >= EDGE_STILL_MOVE)
                    m.still_at = p, m.still_since = now; // 1.1: on the move
                if ((int32_t)(now - m.drape_next) >= 0 &&
                    (!m.fitted || m.force_fit || needsRefit(m, p, want) || losHeightsChanged(m) || edgesDue(m, now)))
                    g_fit_wanted.push_back({&m, p, want});
                m.facing = entityFacing(m, want);
            } else if (m.follow_facing) {
                m.facing = facing;
            }
            m.pos = Vec3{p.x, p.y, p.z + m.z_offset};
            m.map = map;
        }
        if (m.map != map) {
            dropEntity(m);
            continue;
        }
        float pos[3] = {m.pos.x, m.pos.y, m.pos.z};
        if (m.entity) {
            if (m.attach) setPosition(m.entity, pos, m.facing);
            continue;
        }
        if ((int32_t)(now - m.retry_at) < 0) continue; // culled again and again: later
        if (created >= CREATES_PER_FRAME) {
            deferred++;
            continue;
        }
        m.entity = createEntity(m.path, pos, m.facing);
        created++;
        g_ustats.created++;
        if (m.culls) g_ustats.respawned++;
    }
    g_ustats.deferred += deferred;

    // 1.1: merged shapes that settled tell their group (shapemerge_group.h); those whose
    // group changed near them are cut again after the fits.
    if (!g_group.list.empty()) g_group.frame(now, (int)map);

    // 0.9.64: the fits, those waiting longest first, within the frame's budgets: fits,
    // entities, the update's time, and GROUND_RAY_MS of rays (a fit cut short by it goes
    // on next frame from the ground cache, and no other is tried this frame).
    // 1.1 (drapeVersion 3, fitsched_core.h): shapes never fitted first; the fits always have
    // GROUND_RAY_MS from their own start, more only within the update's REFIT_BUDGET_MS.
    // Until then the update's time alone counted, and the work above took it all in Molten
    // Core (17 of 22 rings shown flat, under the rocks, for minutes).
    if (!g_fit_wanted.empty()) {
        std::sort(g_fit_wanted.begin(), g_fit_wanted.end(), [](const FitWanted &a, const FitWanted &b) {
            return fitsched::before(a.m->fitted, a.m->drape_next, b.m->fitted, b.m->drape_next);
        });
        const int64_t f0 = timing::now();
        g_ustats.pre_fit_ms = timing::msSince(t0);
        if (g_ustats.pre_fit_ms > g_ustats.pre_fit_max_ms) g_ustats.pre_fit_max_ms = g_ustats.pre_fit_ms;
        g_ray_deadline = f0 + (int64_t)(GROUND_RAY_MS * (double)timing::freq() / 1000.0);
        for (const FitWanted &w : g_fit_wanted) {
            if (!fitsched::mayStart(refits, created, msSince(t0), msSince(f0))) break;
            Model &m = *w.m;
            bool had = m.entity != nullptr;
            void *before = m.entity;
            g_ray_refused = false;
            if (refit(m, w.p, w.want, now)) {
                refits++;
                if (m.entity != before) created += had;
                if (m.attach) m.facing = entityFacing(m, w.want);
                else m.facing = 0.0f; // the facing is in the fit
                if (m.entity) {
                    float pos[3] = {w.p.x, w.p.y, w.p.z + m.z_offset};
                    setPosition(m.entity, pos, m.facing);
                }
            } else if (g_ray_refused) {
                break;
            }
        }
        g_ray_deadline = 0;
    }

    // 1.1: merged shapes cut again without a fit (recut: no ground ray, the fit's mesh kept),
    // with their own queue (the one marked first first) and budget, after the fits: up to
    // MERGE_RECUTS_PER_FRAME, the second only within the update's budgets (fits and cuts
    // alone, creations, time), the first always. Until 11 Dec (mergeVersion 2) they were queued with the fits, so the
    // fits' budgets, their drape_next order and a fit cut short by the ray budget could keep
    // them waiting for good (22 rings marked and never cut in Molten Core).
    if (!g_group.list.empty())
        for (int cuts = 0; cuts < MERGE_RECUTS_PER_FRAME; cuts++) {
            if (cuts && (refits + cuts >= REFITS_PER_FRAME || created >= CREATES_PER_FRAME ||
                         msSince(t0) >= REFIT_BUDGET_MS))
                break;
            const int i = g_group.nextCut(now, (int)map);
            if (i < 0) break;
            Model &m = g_models[i];
            void *before = m.entity;
            recut(m, groundPoint(m), now); // clears its mark, or sets a retry time
            if (before && m.entity != before) created++;
        }

    double ms = msSince(t0);
    g_ustats.last_ms = ms;
    if (ms > g_ustats.max_ms) g_ustats.max_ms = ms;
    if (ms >= SLOW_UPDATE_MS) {
        g_ustats.slow++;
        if (now - g_last_slow_log >= 10000) {
            g_last_slow_log = now;
            int alive = 0, entities = 0;
            for (const Model &m : usedSlots())
                if (m.id) alive++, entities += m.entity != nullptr;
            LOG("models: slow update %.1f ms: %d models (%d drawn), %d entities created this frame (%d ground "
                "shapes fitted again), %d waiting; so far %llu created, %llu culled by the game, %llu respawned",
                ms, alive, entities, created, refits, deferred, (unsigned long long)g_ustats.created,
                (unsigned long long)g_ustats.culled, (unsigned long long)g_ustats.respawned);
        }
    }
}

// --- Lua -----------------------------------------------------------------------------------

float argf(lua_State L, int i, float def) { return lua::isnumber(L, i) ? (float)lua::tonumber(L, i) : def; }

Model *freeSlot() {
    for (Model &m : g_models)
        if (!m.id) return &m;
    return nullptr;
}

// 0.9.58: the addon of the Lua function that called this C function: the first
// Lua function down the call stack (as alloctrack_core.h's currentBucket), its
// chunk name "@Interface\AddOns\<Name>\...". -1 when it isn't in an addon folder.
int callerAddon(lua_State Lp) {
    uint32_t L = (uint32_t)(uintptr_t)Lp;
    if (L < 0x10000) return -1;
    uint32_t ci = rd<uint32_t>(L + 0x14), base_ci = rd<uint32_t>(L + 0x28), end_ci = rd<uint32_t>(L + 0x24);
    uint32_t stack = rd<uint32_t>(L + 0x1C), stack_last = rd<uint32_t>(L + 0x18);
    if (ci < base_ci || ci > end_ci || ((ci - base_ci) % 0x18) != 0) return -1;
    for (int i = 0; i < 8 && ci > base_ci; i++, ci -= 0x18) {
        uint32_t base = rd<uint32_t>(ci);
        if (base < stack + 16 || base > stack_last) return -1;
        uint32_t func = base - 16;
        if (rd<uint32_t>(func) != 6) continue; // not a function slot
        uint32_t cl = rd<uint32_t>(func + 8);
        if (cl < 0x10000 || rd<uint8_t>(cl + 6)) continue; // C function (this one): its caller
        uint32_t proto = rd<uint32_t>(cl + 0x0C);
        uint32_t src = proto >= 0x10000 ? rd<uint32_t>(proto + 0x20) : 0;
        if (src < 0x10000) return -1;
        char name[modelpool::NAME];
        if (!modelpool::addonOfChunk((const char *)(uintptr_t)(src + 0x10), name, sizeof name)) return -1;
        return g_pool.addonIndex(name);
    }
    return -1;
}

// A refused spawn: counted, and logged at most every 10 s per reason with what holds the pool.
int refuse(int reason, int addon) {
    g_pool.refuse(reason, addon);
    uint32_t now = GetTickCount();
    if ((reason == modelpool::R_POOL_FULL || reason == modelpool::R_ADDON_CAP || reason == modelpool::R_GROUND_FULL) &&
        now - g_refusal_logged[reason] >= 10000) {
        g_refusal_logged[reason] = now;
        char who[256] = "";
        size_t k = 0;
        for (int i = 0; i < g_pool.n && k < sizeof who - 64; i++)
            if (g_pool.a[i].models)
                k += (size_t)snprintf(who + k, sizeof who - k, "%s%s %d", k ? ", " : "", g_pool.a[i].name, g_pool.a[i].models);
        LOG("models: spawn refused (%s) for %s: %d of %d models alive, addon cap %d; held by %s; %u refused for this reason so far",
            modelpool::reasonText(reason), addon >= 0 ? g_pool.a[addon].name : "(no addon)", g_pool.alive,
            g_pool.capacity, g_pool.addonCap(), k ? who : "no addon", g_pool.refusals[reason]);
    }
    return reason;
}

// Room for a new model of `addon`: -1, else the reason (counted).
int admit(int addon) {
    if (!wow::isInGame()) return refuse(modelpool::R_NOT_IN_GAME, addon);
    int r = g_pool.admit(addon);
    if (r < 0 && !freeSlot()) r = modelpool::R_POOL_FULL; // should not happen: the counts follow the slots
    return r < 0 ? -1 : refuse(r, addon);
}

// -> model id, 0 when refused (*reason set)
int spawn(const char *path, Vec3 p, float facing, int addon, int *reason) {
    if (!path || strlen(path) >= sizeof g_models[0].path) return *reason = refuse(modelpool::R_BAD_PATH, addon), 0;
    int r = admit(addon);
    if (r >= 0) return *reason = r, 0;
    Model *slot = freeSlot();
    memset(slot, 0, sizeof *slot);
    strcpy(slot->path, path);
    slot->pos = p;
    slot->facing = facing;
    slot->map = wow::getMapId();
    slot->id = g_next_id++;
    if (slot - g_models >= g_models_end) g_models_end = (int)(slot - g_models) + 1;
    slot->addon = (int16_t)addon;
    g_pool.added(addon);
    drapedRef(slot->path, +1);
    float pos[3] = {p.x, p.y, p.z};
    slot->entity = createEntity(slot->path, pos, facing);
    return slot->id;
}

// Table field (the table is at a positive stack index).
float fieldf(lua_State L, int t, const char *key, float def) {
    lua::pushstring(L, key);
    lua::gettable(L, t);
    float v = argf(L, -1, def);
    lua::pop(L, 1);
    return v;
}

void readShapeIcon(lua_State L, int t, ringmodel::ShapeSpec *s);

// { shape = "circle" | "cone" | "rect", radius, inner, angle, length, back, width,
//   r, g, b, fill, edge, rotation } at stack index t.
bool readSpec(lua_State L, int t, ringmodel::ShapeSpec *s) {
    if (lua::type(L, t) != lua::TTABLE) return false;
    lua::pushstring(L, "shape");
    lua::gettable(L, t);
    char shape[16] = "circle";
    if (lua::isstring(L, -1)) snprintf(shape, sizeof shape, "%s", lua::tostring(L, -1));
    lua::pop(L, 1);
    memset(s, 0, sizeof *s);
    if (equalsNoCase(shape, "circle")) {
        s->kind = ringmodel::CIRCLE;
        s->a = fieldf(L, t, "radius", 5);
        s->b = fieldf(L, t, "inner", 0);
    } else if (equalsNoCase(shape, "cone")) {
        s->kind = ringmodel::CONE;
        s->a = fieldf(L, t, "radius", 10);
        s->b = fieldf(L, t, "angle", 90);
        s->c = fieldf(L, t, "inner", 0);
    } else if (equalsNoCase(shape, "rect")) {
        s->kind = ringmodel::RECT;
        s->a = fieldf(L, t, "length", 10);
        s->b = fieldf(L, t, "back", 0);
        s->c = fieldf(L, t, "width", 4);
    } else {
        return false;
    }
    s->r = fieldf(L, t, "r", 1);
    s->g = fieldf(L, t, "g", 1);
    s->bl = fieldf(L, t, "b", 1);
    s->fill = fieldf(L, t, "fill", 0.25f);
    s->edge = fieldf(L, t, "edge", 0.9f);
    s->rot = fieldf(L, t, "rotation", 0);
    // 0.9.63 patterns (absent: none, the same file as before).
    s->stripe = fieldf(L, t, "stripes", 0);
    s->stripeGap = fieldf(L, t, "stripeGap", s->stripe);
    s->stripeAngle = fieldf(L, t, "stripeAngle", 45);
    s->stripeFill = fieldf(L, t, "stripeFill", fminf(clampf(s->fill, 0, 1) + 0.3f, 1.0f));
    s->dash = fieldf(L, t, "dash", 0);
    s->dashGap = fieldf(L, t, "dashGap", s->dash);
    s->fillEnd = fieldf(L, t, "fillEnd", -1);
    s->fadeIn = fieldf(L, t, "fadeIn", 0); // 1.1: the fade from the contour, over these yards
    // 0.9.59: onTop = true (or non-zero): drawn through walls, terrain and units.
    lua::pushstring(L, "onTop");
    lua::gettable(L, t);
    s->top = lua::isnumber(L, -1) ? lua::tonumber(L, -1) != 0 : lua::toboolean(L, -1);
    lua::pop(L, 1);
    // 1.1 line of sight (circles and cones; with a rect: a bad spec) and zCut. Absent: off,
    // the same file as before.
    lua::pushstring(L, "los");
    lua::gettable(L, t);
    s->los = lua::isnumber(L, -1) ? lua::tonumber(L, -1) != 0 : lua::toboolean(L, -1);
    lua::pop(L, 1);
    s->losRays = (int)clampf(fieldf(L, t, "losRays", 0), 0, 1000);
    s->losFrom = fieldf(L, t, "losFrom", 0);
    s->losTo = fieldf(L, t, "losTo", 0);
    s->losFlags = (uint32_t)clampf(fieldf(L, t, "losFlags", 0), 0, 16777215.0f);
    s->zCut = fieldf(L, t, "zCut", 0);
    s->lift = fieldf(L, t, "lift", 0); // 1.1: draped shapes, yards above the ground (0.2)
    // 1.1: merge = "<group>" (or a number): drawn as one with the addon's other ground shapes
    // of that group (shapemerge_core.h). nil or false: alone.
    lua::pushstring(L, "merge");
    lua::gettable(L, t);
    if (lua::isstring(L, -1)) s->merge = shapemerge::groupOf(lua::tostring(L, -1)); // numbers too
    lua::pop(L, 1);
    if (!normalizeSpec(*s)) return false;
    readShapeIcon(L, t, s); // 1.2
    return true;
}

const char *spellIconTexture(uint32_t spell);
bool setIconTexture(worldicon::Spec &s, const char *given);
bool fieldFlag(lua_State L, int t, const char *key, bool def);

// 1.2: the grey copy of a game texture (iconTint), kept for the session as
// Spells\DPRingX_<n>.blp. file null: it has none (not a texture iconblp_core.h reads).
struct GreyIcon {
    std::string from, path;
    EmbeddedFile *file;
};
constexpr size_t MAX_GREY_ICONS = 128; // 11 KB each for a 64 x 64 icon
std::vector<GreyIcon> g_grey;          // changed by the main thread, under g_files_lock
// A game file's bytes; empty without one, or from 1 MB.
std::vector<uint8_t> readGameFile(const char *from) {
    std::vector<uint8_t> d;
    uint32_t h = 0, got = 0;
    if (fn<uint32_t(__stdcall *)(const char *, uint32_t *)>(0x6477A0)(from, &h) && h) {
        const uint32_t size = fn<uint32_t(__stdcall *)(uint32_t, uint32_t *)>(0x6487F0)(h, nullptr);
        d.resize(size < 1u << 20 ? size : 0);
        if (!d.empty())
            fn<uint32_t(__stdcall *)(uint32_t, uint8_t *, uint32_t, uint32_t *, uint32_t, uint32_t)>(0x648460)(h, d.data(), size, &got, 0, 0);
        if (got != d.size()) d.clear();
        fn<uint32_t(__stdcall *)(uint32_t)>(0x648730)(h);
    }
    return d;
}
// Its path, or null: no copy.
const char *greyIcon(const char *from) {
    for (const GreyIcon &g : g_grey)
        if (equalsNoCase(g.from.c_str(), from)) return g.file ? g.path.c_str() : nullptr;
    if (g_grey.size() >= MAX_GREY_ICONS) return nullptr;
    const std::vector<uint8_t> d = readGameFile(from);
    const std::vector<uint8_t> grey = iconblp::greyCopy(d.data(), d.size());
    char path[40];
    snprintf(path, sizeof path, "%s%u.blp", GREY_PREFIX, (unsigned)g_grey.size() + 1);
    EmbeddedFile *f = grey.empty() ? nullptr : keep(path, grey);
    if (!f) log_write("models: no grey copy of %s (%u bytes): iconTint multiplies its own colours", from, (unsigned)d.size());
    EnterCriticalSection(&g_files_lock);
    g_grey.push_back(GreyIcon{from, path, f});
    LeaveCriticalSection(&g_files_lock);
    return f ? g_grey.back().path.c_str() : nullptr;
}

// 1.2: the texture a ground shape's `icon` names, found once per name: an addon may update
// its shapes every frame, and each look is a search in the game's archives. "": no such file.
// Main thread only.
struct ShapeIconName {
    std::string given, path;
};
std::vector<ShapeIconName> g_shape_icons;
constexpr size_t MAX_SHAPE_ICONS = 256; // then forgotten, all of them
const char *shapeIconTexture(const char *given) {
    for (const ShapeIconName &i : g_shape_icons)
        if (i.given == given) return i.path.c_str();
    worldicon::Spec w = worldicon::defaults();
    const bool ok = setIconTexture(w, given) && strlen(w.texture) < sizeof ringmodel::ShapeSpec::icon;
    static int logged;
    if (!ok && logged < 20) {
        logged++;
        log_write("models: ground shape icon \"%.128s\": no such texture, the shape is drawn without it", given);
    }
    if (g_shape_icons.size() >= MAX_SHAPE_ICONS) g_shape_icons.clear();
    g_shape_icons.push_back(ShapeIconName{given, ok ? w.texture : ""});
    return g_shape_icons.back().path.c_str();
}

// 1.2: the icon melted in a ground shape, from the table at t; s is normalized already.
//   icon          a spell id, or a game path as DP_SpawnIcon's texture; absent, false: none
//   iconAlpha     0-1 (0.6)
//   iconSize      of the largest circle the shape holds (1; 0.1-3)
//   iconFade      yards over which its round edge fades (30% of its radius, of its circle's at most)
//   iconBlend     "add": added to the ground's light; else blended over it
//   iconTint      true: in the shape's colour, light only
//   iconFace      its top away from the camera at this call (true); false: along the shape's facing
//   iconRotation  degrees, on top of iconFace or of the shape's facing (0)
// One the game does not have (a spell without an icon, a wrong path): the shape without it,
// counted in shapeIconsMissing.
void readShapeIcon(lua_State L, int t, ringmodel::ShapeSpec *s) {
    lua::pushstring(L, "icon");
    lua::gettable(L, t);
    const int ty = lua::type(L, -1);
    const char *path = "";
    if (lua::isnumber(L, -1)) { // a string of digits too
        const char *of = spellIconTexture((uint32_t)shapepath::within((float)lua::tonumber(L, -1), 0, 1e8f));
        if (of) path = shapeIconTexture(of);
    } else if (ty == lua::TSTRING) {
        path = shapeIconTexture(lua::tostring(L, -1));
    }
    const bool asked = ty != lua::TNIL && (ty != lua::TBOOLEAN || lua::toboolean(L, -1));
    if (!path[0] && asked) g_ustats.shape_icons_missing++;
    snprintf(s->icon, sizeof s->icon, "%s", path);
    lua::pop(L, 1);
    if (!s->icon[0]) return;
    s->iconAlpha = fieldf(L, t, "iconAlpha", 0.6f);
    s->iconSize = fieldf(L, t, "iconSize", 1);
    s->iconFade = fieldf(L, t, "iconFade", -1);
    s->iconFace = fieldFlag(L, t, "iconFace", true);
    s->iconTurn = s->iconRotation = fieldf(L, t, "iconRotation", 0);
    s->iconR = s->iconG = s->iconB = 1;
    lua::pushstring(L, "iconBlend");
    lua::gettable(L, t);
    s->iconAdd = lua::isstring(L, -1) && equalsNoCase(lua::tostring(L, -1), "add");
    lua::pop(L, 1);
    if (fieldFlag(L, t, "iconTint", false)) {
        s->iconAdd = true; // blended, its dark parts would blacken the ground
        s->iconR = s->r, s->iconG = s->g, s->iconB = s->bl;
        if (const char *grey = greyIcon(s->icon)) snprintf(s->icon, sizeof s->icon, "%s", grey);
    }
    shapepath::normalizeIcon(*s);
}

const char *SHAPE_USAGE = "{ shape = \"circle\" | \"cone\" | \"rect\", radius, inner, angle, length, back, width, "
                          "r, g, b, fill, edge, rotation, onTop, stripes, stripeGap, stripeAngle, stripeFill, "
                          "dash, dashGap, fillEnd, fadeIn, los, losRays, losFrom, losTo, losFlags, zCut, lift, merge, "
                          "icon, iconAlpha, iconSize, iconFade, iconBlend, iconTint, iconFace, iconRotation }";

// DP_ShapeModelPath(spec) -> path of a flat filled shape, for DP_SpawnModel / DP_AttachModel
int __fastcall luaShapeModelPath(lua_State L) {
    ringmodel::ShapeSpec s;
    if (!readSpec(L, 1, &s)) {
        char msg[600];
        snprintf(msg, sizeof msg, "Usage: DP_ShapeModelPath(%s)", SHAPE_USAGE);
        lua::error(L, msg);
        return 0;
    }
    char path[96];
    shapePath(path, sizeof path, s);
    lua::pushstring(L, path);
    return 1;
}

// DP_GroundHeight(x, y [, z]) -> ground height near z (default: your height), or nil
int __fastcall luaGroundHeight(lua_State L) {
    uint32_t player = wow::getLocalPlayer();
    if (!lua::isnumber(L, 1) || !lua::isnumber(L, 2) || !wow::isInGame() || !player) return 0;
    float z = argf(L, 3, wow::getUnitPosition(player).z), out;
    if (!groundHeight(argf(L, 1, 0), argf(L, 2, 0), z, &out)) return 0;
    lua::pushnumber(L, out);
    return 1;
}

// The ground shape for this spec at this spot (0.9.64: in the world update, within the
// frame's ray budget). *key: the heights of the mesh (ringmodel::heightKey). FIT_SAME:
// they are `same` (non-zero), no file made. FIT_NEW: *path is the file, built now or
// one kept for the same spec at the same spot.
// A ground shape file kept under `key` (fitShape's spec + spot): its path in path_out. False
// when there is no room (every kept file in use). lookup (1.1, a merged shape's cut): the
// file kept for the same key, if any, instead of a new one.
bool keptRoom() {
    for (int pass = 0; pass < 2; pass++) {
        if (pass) reapDraped(true); // make room from the unused ones
        EnterCriticalSection(&g_files_lock);
        const size_t kept = g_draped.size();
        LeaveCriticalSection(&g_files_lock);
        if ((int)kept < MAX_DRAPED) return true;
    }
    return false; // all in use
}

bool storeFile(const ringmodel::ShapeSpec &s, const ringmodel::Mesh &mesh, const char *key, bool lookup,
               char *path_out, size_t path_n, size_t *bytes_out) {
    EnterCriticalSection(&g_files_lock);
    if (lookup)
        for (const Draped &d : g_draped)
            if (d.key == key) {
                snprintf(path_out, path_n, "%s", d.path.c_str());
                LeaveCriticalSection(&g_files_lock);
                return true;
            }
    LeaveCriticalSection(&g_files_lock);
    if (!keptRoom()) return false;
    std::vector<uint8_t> bytes = ringmodel::drapedFile(s, mesh);
    if (bytes_out) *bytes_out = bytes.size();
    char path[64];
    snprintf(path, sizeof path, "%s%u.m2", DRAPED_PREFIX, (unsigned)(g_draped_serial + 1));
    bool out = false;
    EnterCriticalSection(&g_files_lock);
    if (EmbeddedFile *file = keep(path, bytes)) {
        g_draped_serial++;
        // refs 0 until a slot counts it; freed after the grace time if never used.
        g_draped.push_back(Draped{key, path, file, 0, GetTickCount() + DRAPED_GRACE_MS});
        snprintf(path_out, path_n, "%s", path);
        out = true;
    }
    LeaveCriticalSection(&g_files_lock);
    return out;
}

FitResult fitShape(const ringmodel::ShapeSpec &s, Vec3 p, float facing, uint64_t same, uint64_t *key_out, char *path_out,
                   size_t path_n, float eye, float to, const Model *merged, bool edges) {
    char key[200];
    shapeKey(key, sizeof key, s);
    size_t kl = strlen(key);
    snprintf(key + kl, sizeof key - kl, "@%.1f,%.1f,%.1f,%.2f%s", (double)p.x, (double)p.y, (double)p.z, (double)facing,
             edges ? "" : "~"); // 1.1: ~ a fit on the move (the grid's heights only)
    kl = strlen(key);
    if (s.los) snprintf(key + kl, sizeof key - kl, "#%.1f,%.1f", (double)eye, (double)to); // 1.1
    // Same spec at the same spot while its file is kept (in use or waiting): reuse it.
    EnterCriticalSection(&g_files_lock);
    bool hit = false;
    if (!merged) { // 1.1: a merged shape's file also depends on its group: looked up after the cut
        for (const Draped &d : g_draped)
            if (d.key == key) {
                snprintf(path_out, path_n, "%s", d.path.c_str());
                hit = true;
                break;
            }
    }
    LeaveCriticalSection(&g_files_lock);
    if (hit && !same) return *key_out = 0, FIT_NEW; // (a key of 0: a later fit makes a file)

    const int64_t ft = fstats::begin(); // frame counter groundFit
    const int64_t t0 = timing::now();
    int rays = 0, misses = 0;
    ringmodel::DrapeHeights h = {};
    g_ground.setMap(wow::getMapId());
    g_edge_ground.setMap(wow::getMapId());
    uint64_t cast0 = g_ground.stats.cast, edge0 = g_edge_ground.stats.cast;
    const float step = ringmodel::drapeStep(ringmodel::shapeExtent(s));
    g_ray_refused = false;
    // 1.1: the line of sight radii first (from the cache, or cast within the frame's budget).
    ringmodel::Outline outline;
    int los_rays = 0;
    if (s.los) {
        const int64_t l0 = timing::now();
        const float PI = 3.14159265359f;
        const float turn = facing + s.rot * PI / 180.0f;
        const float span = s.kind == ringmodel::CONE ? clampf(s.b, 1, 360) * PI / 180.0f : losradii::TAU;
        std::vector<uint8_t> need = losradii::neededDirs(s.losRays, turn, span);
        bool known = false;
        losradii::Radii &rd = g_los.get(
            losradii::makeKey(wow::getMapId(), p.x, p.y, p.z, eye, to, s.a, s.losRays, s.losFlags), &known);
        // A target's ground: the shapes' cached ground rays, on the draping grid (the fit's
        // own samples ask the same x, y): from 2.5 yards above the point's z, then from
        // higher for a slope up; none: the point's z.
        const double ds = step;
        auto ground = [&](float x, float y, float *z) -> bool {
            float gx = (float)(floor((double)x / ds + 0.5) * ds), gy = (float)(floor((double)y / ds + 0.5) * ds);
            float d = hypotf(x - p.x, y - p.y);
            if (cachedGroundRay(gx, gy, p.z + 2.5f, p.z - 40.0f, z)) return true;
            if (g_ray_refused) return false;
            if (cachedGroundRay(gx, gy, p.z + 2.5f + 0.8f * d, p.z - 40.0f, z)) return true;
            if (g_ray_refused) return false;
            *z = p.z;
            return true;
        };
        const uint32_t flags = s.losFlags;
        auto ray = [&](const float *a, const float *b, float *f) { return losRay(a, b, flags, f); };
        losradii::Counts c;
        bool done = losradii::compute(rd, losradii::Params{s.a, s.losRays, eye, to}, p.x, p.y, p.z, need, ray, ground, &c);
        const double los_ms = timing::msSince(l0);
        g_los.stats.rays += (uint64_t)c.rays;
        g_los.stats.ms += los_ms;
        if (!done) {
            g_los.stats.pending++;
            fstats::add(fstats::GROUND_FIT, 0, (uint64_t)((int)(g_ground.stats.cast - cast0) + c.rays), ft);
            return FIT_PENDING;
        }
        g_los.stats.fits++;
        if (c.dirs == 0) g_los.stats.cacheHits++;
        outline = losradii::outline(rd, need, turn, s.a);
        if (g_los_logged < LOG_LOS && c.dirs > 0) {
            g_los_logged++;
            log_write("models: line of sight %s: %d directions of %d (%d known already), %d rays cast, %d middle "
                      "directions, %d cut short; eyes %.1f, target %.1f above the ground; %.2f ms",
                      key, (int)std::count(need.begin(), need.end(), 1), s.losRays, c.cachedDirs, c.rays, c.mids,
                      c.cut, (double)eye, (double)to, los_ms);
        }
        los_rays = c.rays;
    }
    ringmodel::Mesh mesh =
        ringmodel::drapeMeshEdges(s.los ? ringmodel::shapeMesh(s, step, &outline) : flatMesh(s, step), step, p.x, p.y,
                                  p.z, facing, &cachedGroundRay, &cachedEdgeRay, &rays, &misses, &h,
                                  ringmodel::liftOf(s), nullptr, edges);
    rays += los_rays;
    // 1.1: and the line of sight rays, and the edges'
    int cast = (int)(g_ground.stats.cast - cast0 + g_edge_ground.stats.cast - edge0) + los_rays;
    if (g_ray_refused) { // out of rays this frame: again next frame, these from the cache
        fstats::add(fstats::GROUND_FIT, 0, (uint64_t)cast, ft);
        return FIT_PENDING;
    }
    ringmodel::applyZCut(mesh, s.zCut); // 1.1
    *key_out = ringmodel::heightKey(mesh);
    // 1.1: the outline too (heightKey only has the heights); the same outline in shape space
    // turned by the facing difference is the same shape, as heightKey's meshes.
    if (s.los) *key_out ^= outline.hash() * 0x9E3779B97F4A7C15ull;
    if (merged) { // 1.1: keep the mesh before the cut (refit takes it), then cut it
        const int64_t c0 = timing::now();
        static std::vector<shapemerge::Other> others;
        shapemerge::copyMesh(g_cut_mesh, mesh);
        g_cut_outline = outline;
        g_cut_base = *key_out;
        othersOf(*merged, p.x, p.y, others);
        shapemerge::Result cut =
            shapemerge::applySafe(mesh, g_cut_mesh, p.x, p.y, p.z, 0.0f, facing, others, &s, s.los ? &outline : nullptr);
        if (ringmodel::hasFadeIn(s) && !others.empty()) g_ustats.merge_fades++;
        if (cut.whole) mergeWhole(key, mesh);
        *key_out ^= cut.hash * MERGE_KEY_MIX;
        kl = strlen(key);
        snprintf(key + kl, sizeof key - kl, "|M%016llX", (unsigned long long)*key_out);
        g_ustats.merge_cuts++;
        g_ustats.merge_ms += timing::msSince(c0);
    }
    if (same && *key_out == same) {
        fstats::add(fstats::GROUND_FIT, 1, (uint64_t)cast, ft);
        return FIT_SAME;
    }
    if (hit) {
        fstats::add(fstats::GROUND_FIT, 1, (uint64_t)cast, ft);
        return FIT_NEW;
    }
    const uint32_t serial0 = g_draped_serial;
    size_t nbytes = 0;
    bool out = storeFile(s, mesh, key, merged != nullptr, path_out, path_n, &nbytes);
    const double fit_ms = timing::msSince(t0);
    fstats::add(fstats::GROUND_FIT, 1, (uint64_t)cast, ft);
    if (!out) return FIT_FULL;
    out = g_draped_serial != serial0; // made now (else a merged shape's same cut, kept): logged
    // 0.9.30: heights too. The z given vs the ground found under the centre, the
    // vertices (ground + DRAPE_LIFT), and DP_GroundHeight's answer for the centre.
    // Only for the log: its two rays are not spent on every fit.
    bool odd = fabsf(h.centre - p.z) > 0.5f;
    static int odd_logged;
    if (out && ((int)g_draped_serial <= LOG_DRAPED || (odd && odd_logged < 40))) {
        if (odd) odd_logged++;
        float gh = 0;
        bool have_gh = groundHeight(p.x, p.y, p.z, &gh);
        char ghs[24];
        if (have_gh) snprintf(ghs, sizeof ghs, "%.2f", (double)gh);
        else snprintf(ghs, sizeof ghs, "none");
        log_write("models: ground shape %s: %d rays (%d cast, the others cached; %d without ground), %.2f ms, %u "
                  "bytes; z given %.2f, ground under the centre %.2f (DP_GroundHeight %s), vertices %.2f to %.2f",
                  key, rays, cast, misses, fit_ms,
                  (unsigned)nbytes, (double)p.z, (double)h.centre, ghs, (double)h.lo, (double)h.hi);
    }
    return FIT_NEW;
}

// DP_SpawnGroundShape(spec, x, y [, z [, facing]]) -> id | nil: the shape laid over the
// ground and buildings around (x, y). z: a height near the ground there (default: the
// ground under x, y near your height).
// nil and the reason of a refused spawn.
int pushRefused(lua_State L, int reason) {
    lua::pushnil(L);
    lua::pushstring(L, modelpool::reasonText(reason));
    return 2;
}

// 0.9.64: a ground shape slot, shown flat (the DPRingS_ file of the spec, turned by
// `facing`) until the world update fits it to the ground (tick: within the frame's
// budget, the shapes waiting longest first). Nothing is sampled in the Lua call.
Model *spawnGroundShape(const ringmodel::ShapeSpec &s, Vec3 p, float facing, int addon, int *reason) {
    char flat[96];
    shapePath(flat, sizeof flat, s);
    int id = spawn(flat, p, facing, addon, reason);
    if (!id) return nullptr;
    Model *m = findModel(id);
    m->drape = true;
    m->spec = s;
    m->drape_at = p;
    m->drape_facing = m->fit_facing = facing;
    m->drape_ms = 0;
    m->drape_move = 1;
    m->drape_next = GetTickCount();
    if (s.merge) mergeJoin(*m); // 1.1: shown flat, its group's shapes nearby are cut around it
    return m;
}

int __fastcall luaSpawnGroundShape(lua_State L) {
    ringmodel::ShapeSpec s;
    if (lua::type(L, 1) != lua::TTABLE || !lua::isnumber(L, 2) || !lua::isnumber(L, 3)) {
        char msg[600];
        snprintf(msg, sizeof msg, "Usage: DP_SpawnGroundShape(%s, x, y [, z [, facing]])", SHAPE_USAGE);
        lua::error(L, msg);
        return 0;
    }
    int addon = callerAddon(L);
    if (!readSpec(L, 1, &s)) return pushRefused(L, refuse(modelpool::R_BAD_SPEC, addon)); // unknown shape
    uint32_t player = wow::getLocalPlayer();
    if (!player) return pushRefused(L, refuse(modelpool::R_NOT_IN_GAME, addon));
    int r = admit(addon); // before building the shape's file
    if (r >= 0) return pushRefused(L, r);
    Vec3 p = {argf(L, 2, 0), argf(L, 3, 0), 0};
    if (lua::isnumber(L, 4)) p.z = argf(L, 4, 0);
    else if (!groundHeight(p.x, p.y, wow::getUnitPosition(player).z, &p.z)) p.z = wow::getUnitPosition(player).z;
    float facing = argf(L, 5, 0);
    faceIcon(s, p, facing);
    Model *m = spawnGroundShape(s, p, facing, addon, &r);
    if (!m) return pushRefused(L, r);
    lua::pushnumber(L, m->id);
    return 1;
}

// DP_AttachGroundShape(spec, unit [, turn [, interval [, move]]]) -> id | nil, reason:
// a ground shape that follows a unit (GUID "0x..." or unit token) and is fitted to the
// ground again when the unit has moved `move` yards (default 1, 0.2-20), risen or sunk
// a yard, or (turn) turned 8 degrees; at most every `interval` ms (default 100,
// 0-5000). Between two fits the last one follows the unit. turn: cones and rects turn
// with the unit; else they keep the unit's facing at this call. Removed like any model
// (DP_RemoveModel), and when the unit is no longer known. Reasons: those of
// DP_SpawnGroundShape, and "no unit".
int __fastcall luaAttachGroundShape(lua_State L) {
    if (lua::type(L, 1) != lua::TTABLE || !lua::isstring(L, 2)) {
        char msg[600];
        snprintf(msg, sizeof msg, "Usage: DP_AttachGroundShape(%s, unit [, turn [, interval [, move]]])", SHAPE_USAGE);
        lua::error(L, msg);
        return 0;
    }
    int addon = callerAddon(L);
    ringmodel::ShapeSpec s;
    if (!readSpec(L, 1, &s)) return pushRefused(L, refuse(modelpool::R_BAD_SPEC, addon));
    if (!wow::getLocalPlayer()) return pushRefused(L, refuse(modelpool::R_NOT_IN_GAME, addon));
    uint64_t guid = resolveUnit(lua::tostring(L, 2));
    Vec3 p;
    float facing = 0;
    if (!guid || !unitPosition(guid, &p, &facing)) {
        lua::pushnil(L);
        lua::pushstring(L, "no unit");
        return 2;
    }
    bool turn = lua::isnumber(L, 3) ? argf(L, 3, 0) != 0 : lua::toboolean(L, 3);
    int r = admit(addon);
    if (r >= 0) return pushRefused(L, r);
    faceIcon(s, p, facing);
    Model *m = spawnGroundShape(s, p, facing, addon, &r);
    if (!m) return pushRefused(L, r);
    m->attach = guid;
    m->follow_facing = turn;
    m->drape_ms = (uint16_t)clampf(argf(L, 4, 100), 0, 5000);
    m->drape_move = clampf(argf(L, 5, 1), 0.2f, 20);
    lua::pushnumber(L, m->id);
    return 1;
}

// DP_UpdateGroundShape(id, spec) -> 1 | nil, reason (0.9.64): a new spec (colour, size,
// shape...) for a ground shape (DP_SpawnGroundShape / DP_AttachGroundShape), without
// removing it: fitted again at once (within the frame's budget), the old fit shown until
// the new one is made. The same spec does nothing. Reasons: "no model", "not a ground
// shape", "bad spec".
int __fastcall luaUpdateGroundShape(lua_State L) {
    if (!lua::isnumber(L, 1) || lua::type(L, 2) != lua::TTABLE) {
        char msg[600];
        snprintf(msg, sizeof msg, "Usage: DP_UpdateGroundShape(id, %s)", SHAPE_USAGE);
        lua::error(L, msg);
        return 0;
    }
    Model *m = findModel((int)lua::tonumber(L, 1));
    if (!m || !m->drape) {
        lua::pushnil(L);
        lua::pushstring(L, m ? "not a ground shape" : "no model");
        return 2;
    }
    ringmodel::ShapeSpec s;
    if (!readSpec(L, 2, &s)) return pushRefused(L, refuse(modelpool::R_BAD_SPEC, callerAddon(L)));
    faceIcon(s, groundPoint(*m), shownFacing(*m)); // 1.2
    if (shapepath::keepsTurn(m->spec, s)) s.iconTurn = m->spec.iconTurn;
    if (memcmp(&s, &m->spec, sizeof s) != 0) {
        const bool was = m->spec.merge != 0, group = was && s.merge == m->spec.merge;
        if (was && !group) mergeLeave(*m); // 1.1: out of its group, or into another
        m->spec = s;
        if (s.merge && !group) mergeJoin(*m); // (same group: the fit below tells it)
        m->force_fit = true;
        m->drape_next = GetTickCount();
        g_ustats.updates++;
    }
    lua::pushnumber(L, 1);
    return 1;
}

// --- Spell icons (1.2) -------------------------------------------------------------------

const char *ICON_USAGE = "{ spell = id | texture = \"Interface\\\\Icons\\\\...\", size, alpha, float, height, "
                         "duration, onTop, untilDeath } | spell id | texture";

// The icon of a spell: Spell.dbc's SpellIconID (0x1D4 in the client's row), then
// SpellIcon.dbc (loaded by 0x54F4B0 into 0xC0D7E4): rows by id, its highest id; { id, path }.
const char *spellIconTexture(uint32_t spell) {
    constexpr uintptr_t SPELL_ROWS = 0xC0D788, SPELL_MAX = 0xC0D78C, SPELL_ICON_ID = 0x1D4, ICON_ROWS = 0xC0D7EC, ICON_MAX = 0xC0D7F0;
    auto row = [](uintptr_t rows, uintptr_t max, uint32_t id) -> uint32_t {
        const uint32_t t = rd<uint32_t>(rows);
        if (!id || (int32_t)id < 0 || id > rd<uint32_t>(max) || !wow::isValidPtr(t)) return 0;
        const uint32_t r = rd<uint32_t>(t + 4 * id);
        return wow::isValidPtr(r) ? r : 0;
    };
    const uint32_t s = row(SPELL_ROWS, SPELL_MAX, spell);
    const uint32_t i = s ? row(ICON_ROWS, ICON_MAX, rd<uint32_t>(s + SPELL_ICON_ID)) : 0;
    const uint32_t p = i ? rd<uint32_t>(i + 4) : 0;
    return wow::isValidPtr(p) ? (const char *)(uintptr_t)p : nullptr;
}

bool gameFileExists(const char *path) {
    uint32_t h = 0;
    if (!fn<uint32_t(__stdcall *)(const char *, uint32_t *)>(0x6477A0)(path, &h) || !h) return false;
    fn<uint32_t(__stdcall *)(uint32_t)>(0x648730)(h);
    return true;
}

// s.texture from what the addon gave. False: no such file.
bool setIconTexture(worldicon::Spec &s, const char *given) {
    char path[worldicon::TEXTURE_MAX];
    for (int i = 0; worldicon::texturePath(given, i, path, sizeof path); i++)
        if (equalsNoCase(path, s.texture) || gameFileExists(path)) return strcpy(s.texture, path), true;
    return false;
}

bool fieldFlag(lua_State L, int t, const char *key, bool def) {
    lua::pushstring(L, key);
    lua::gettable(L, t);
    const int ty = lua::type(L, -1);
    const bool v = ty == lua::TNIL ? def : ty == lua::TNUMBER ? lua::tonumber(L, -1) != 0 : lua::toboolean(L, -1);
    lua::pop(L, 1);
    return v;
}

// The icon at stack index t over *s (the defaults, or an icon's own for an update: only the
// fields given change). *seconds: its duration, < 0 when not given. -1, or a refusal reason.
//   spell / texture   a spell id, or a game path (.blp or .tga, the extension may be left out)
//   size, alpha       yards (0.2-20), 0-1
//   float             true, or yards (0-5): moves slowly up and down
//   height            yards from the anchor to its lower edge (-50 to 50)
//   duration          seconds, then it is removed (0: none)
//   onTop, untilDeath drawn through walls; removed when its unit dies
int readIcon(lua_State L, int t, worldicon::Spec *s, float *seconds, bool need_texture) {
    *seconds = -1;
    const int ty = lua::type(L, t);
    bool given = false, found = false;
    if (ty == lua::TNUMBER || ty == lua::TSTRING) {
        given = true;
        // (a string of digits is a number for lua_isnumber: a spell id too)
        found = lua::isnumber(L, t) ? setIconTexture(*s, spellIconTexture((uint32_t)clampf(argf(L, t, 0), 0, 1e8f)))
                                    : setIconTexture(*s, lua::tostring(L, t));
    } else {
        lua::pushstring(L, "spell");
        lua::gettable(L, t);
        if (lua::isnumber(L, -1)) given = true, found = setIconTexture(*s, spellIconTexture((uint32_t)clampf(argf(L, -1, 0), 0, 1e8f)));
        lua::pop(L, 1);
        lua::pushstring(L, "texture");
        lua::gettable(L, t);
        if (!found && lua::isstring(L, -1)) given = true, found = setIconTexture(*s, lua::tostring(L, -1));
        lua::pop(L, 1);
        s->size = fieldf(L, t, "size", s->size);
        s->alpha = fieldf(L, t, "alpha", s->alpha);
        s->height = fieldf(L, t, "height", s->height);
        *seconds = fieldf(L, t, "duration", -1);
        s->top = fieldFlag(L, t, "onTop", s->top);
        s->untilDeath = fieldFlag(L, t, "untilDeath", s->untilDeath);
        lua::pushstring(L, "float");
        lua::gettable(L, t);
        if (lua::isnumber(L, -1)) s->bob = argf(L, -1, 0);
        else if (lua::type(L, -1) != lua::TNIL) s->bob = lua::toboolean(L, -1) ? worldicon::DEFAULT_FLOAT : 0;
        lua::pop(L, 1);
    }
    if (given ? !found : need_texture) return modelpool::R_NO_TEXTURE;
    return worldicon::normalize(*s) ? -1 : (int)modelpool::R_BAD_SPEC;
}

// The icon's file, made now or kept. False: no room (every kept file in use).
bool iconFile(const worldicon::Spec &s, char *path, size_t n) {
    worldicon::filePath(path, n, s);
    bool have = false;
    EnterCriticalSection(&g_files_lock);
    for (Draped &d : g_draped)
        if (d.key == path) {
            have = true;
            if (d.refs == 0) d.free_at = GetTickCount() + DRAPED_GRACE_MS;
            break;
        }
    LeaveCriticalSection(&g_files_lock);
    if (have) return true;
    if (!keptRoom()) return false;
    EmbeddedFile *f = keep(path, worldicon::iconModel(s));
    if (!f) return false;
    EnterCriticalSection(&g_files_lock);
    g_draped.push_back(Draped{path, path, f, 0, GetTickCount() + DRAPED_GRACE_MS});
    LeaveCriticalSection(&g_files_lock);
    return true;
}

bool iconArg(lua_State L, int i) {
    const int t = lua::type(L, i);
    return t == lua::TTABLE || t == lua::TNUMBER || t == lua::TSTRING;
}

// An icon over `at` (guid 0) or over a unit or game object. -> its id, or nil, reason
int spawnIcon(lua_State L, Vec3 at, uint64_t guid, worldicon::Anchor a) {
    const int addon = callerAddon(L);
    int r = admit(addon);
    if (r >= 0) return pushRefused(L, r);
    worldicon::Spec s = worldicon::defaults();
    float seconds;
    r = readIcon(L, 1, &s, &seconds, true);
    if (r < 0 && !guid && !finitePoint(at)) r = modelpool::R_BAD_SPEC;
    if (r >= 0) return pushRefused(L, refuse(r, addon));
    char path[sizeof g_models[0].path];
    if (!iconFile(s, path, sizeof path)) return pushRefused(L, refuse(modelpool::R_GROUND_FULL, addon));
    // The slot first, where the icon goes: the entity is made there.
    Model probe = {};
    probe.ispec = s;
    probe.at = at;
    if (guid) setIconTarget(probe, guid, a);
    const uint32_t now = GetTickCount();
    if (!placeIcon(probe, now)) {
        lua::pushnil(L);
        lua::pushstring(L, "no unit"); // dead, with untilDeath
        return 2;
    }
    const int id = spawn(path, probe.pos, 0, addon, &r);
    if (!id) return pushRefused(L, r);
    Model *m = findModel(id);
    m->icon = true;
    m->ispec = s;
    m->at = at;
    m->attach = guid;
    m->anchor = probe.anchor;
    m->follow = probe.follow;
    m->expire_at = worldicon::expiry(seconds, now);
    lua::pushnumber(L, id);
    return 1;
}

int __fastcall luaSpawnIcon(lua_State L) {
    if (!iconArg(L, 1) || !lua::isnumber(L, 2) || !lua::isnumber(L, 3)) {
        char msg[300];
        snprintf(msg, sizeof msg, "Usage: DP_SpawnIcon(%s, x, y [, z])", ICON_USAGE);
        lua::error(L, msg);
        return 0;
    }
    const uint32_t player = wow::getLocalPlayer();
    if (!wow::isInGame() || !player) return pushRefused(L, refuse(modelpool::R_NOT_IN_GAME, callerAddon(L)));
    Vec3 p = {argf(L, 2, 0), argf(L, 3, 0), 0};
    if (lua::isnumber(L, 4)) p.z = argf(L, 4, 0);
    else {
        const float z = wow::getUnitPosition(player).z;
        if (!finitePoint(p) || !groundHeight(p.x, p.y, z, &p.z)) p.z = z;
    }
    return spawnIcon(L, p, 0, worldicon::POINT);
}

int __fastcall luaAttachIcon(lua_State L) {
    if (!iconArg(L, 1) || !lua::isstring(L, 2)) {
        char msg[300];
        snprintf(msg, sizeof msg, "Usage: DP_AttachIcon(%s, unit or GUID)", ICON_USAGE);
        lua::error(L, msg);
        return 0;
    }
    if (!wow::isInGame() || !wow::getLocalPlayer())
        return pushRefused(L, refuse(modelpool::R_NOT_IN_GAME, callerAddon(L)));
    const uint64_t guid = resolveUnit(lua::tostring(L, 2));
    worldicon::Anchor a;
    if (!iconTarget(guid, &a)) {
        lua::pushnil(L);
        lua::pushstring(L, "no unit");
        return 2;
    }
    return spawnIcon(L, Vec3{0, 0, 0}, guid, a);
}

// Reasons: "no model", "not an icon", "no texture", "bad spec", "ground shapes full" (no room
// for its file): the icon stays as it was.
int __fastcall luaUpdateIcon(lua_State L) {
    if (!lua::isnumber(L, 1) || !iconArg(L, 2)) {
        char msg[300];
        snprintf(msg, sizeof msg, "Usage: DP_UpdateIcon(id, %s)", ICON_USAGE);
        lua::error(L, msg);
        return 0;
    }
    Model *m = findModel((int)lua::tonumber(L, 1));
    if (!m || !m->icon) {
        lua::pushnil(L);
        lua::pushstring(L, m ? "not an icon" : "no model");
        return 2;
    }
    worldicon::Spec s = m->ispec;
    float seconds;
    int r = readIcon(L, 2, &s, &seconds, false);
    if (r >= 0) return pushRefused(L, refuse(r, callerAddon(L)));
    if (!worldicon::sameFile(s, m->ispec)) {
        char path[sizeof m->path];
        if (!iconFile(s, path, sizeof path)) return pushRefused(L, refuse(modelpool::R_GROUND_FULL, callerAddon(L)));
        if (m->entity) {
            float pos[3] = {m->pos.x, m->pos.y, m->pos.z};
            if (void *e = createEntity(path, pos, 0)) {
                dropEntity(*m);
                m->entity = e;
                g_ustats.created++;
            } else {
                dropEntity(*m); // made by the next update
            }
        }
        drapedRef(path, +1);
        drapedRef(m->path, -1);
        strcpy(m->path, path);
    }
    m->ispec = s;
    if (seconds >= 0) m->expire_at = worldicon::expiry(seconds, GetTickCount());
    lua::pushnumber(L, 1);
    return 1;
}

using lua::setField;

// DP_GetAreaEffects([range]) -> { { guid, caster, spellId, radius, x, y, z, facing, bytes }, ... }
// The spell areas (dynamic objects: Rain of Fire, Blizzard, Consecration, ground
// patches...) the client knows within range yards of you (default 100).
int __fastcall luaGetAreaEffects(lua_State L) {
    lua::newtable(L);
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    uint32_t player = wow::getLocalPlayer();
    if (!om || !player) return 1;
    float range = argf(L, 1, 100), range_sq = range * range;
    Vec3 pp = wow::getUnitPosition(player);
    int n = 0;
    for (uint32_t cur = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET); cur != 0 && (cur & 1) == 0;
         cur = rd<uint32_t>(cur + 0x3C)) {
        if (!wow::isValidPtr(cur) || rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET) != TYPE_DYNAMICOBJECT) continue;
        uint32_t d = wow::getDescriptor(cur);
        if (!wow::isValidPtr(d)) continue;
        float x = rd<float>(d + DESC_DYN_POS), y = rd<float>(d + DESC_DYN_POS + 4), z = rd<float>(d + DESC_DYN_POS + 8);
        float dx = x - pp.x, dy = y - pp.y, dz = z - pp.z;
        if (dx * dx + dy * dy + dz * dz > range_sq) continue;
        char guid[24], caster[24];
        snprintf(guid, sizeof guid, "0x%016llX", (unsigned long long)rd<uint64_t>(cur + addr::OBJECT_GUID_OFFSET));
        snprintf(caster, sizeof caster, "0x%016llX", (unsigned long long)rd<uint64_t>(d + DESC_DYN_CASTER));
        lua::pushnumber(L, ++n);
        lua::newtable(L);
        setField(L, "guid", guid);
        setField(L, "caster", caster);
        setField(L, "spellId", rd<uint32_t>(d + DESC_DYN_SPELL));
        setField(L, "radius", rd<float>(d + DESC_DYN_RADIUS));
        setField(L, "x", x);
        setField(L, "y", y);
        setField(L, "z", z);
        setField(L, "facing", rd<float>(d + DESC_DYN_POS + 12));
        setField(L, "bytes", rd<uint32_t>(d + DESC_DYN_BYTES));
        lua::settable(L, -3);
    }
    return 1;
}

// DP_ScanAreaEffects(out, [range], [filter]) -> n (0.9.39): DP_GetAreaEffects for
// addons that poll. out[1..n] are filled with the same fields, reusing the tables
// already there (a new one only where out[i] is not a table); entries past n are
// left as they are. filter: a table whose keys are spell ids; others are skipped
// before anything is pushed. Once out holds tables for the usual count, a scan
// allocates nothing: the field names are constant strings, and the GUID strings
// of areas still listed are already interned (out holds them).
int __fastcall luaScanAreaEffects(lua_State L) {
    if (lua::type(L, 1) != lua::TTABLE) {
        lua::error(L, "Usage: DP_ScanAreaEffects(out [, range [, filter]]) -> n");
        return 0;
    }
    float range = lua::isnumber(L, 2) ? (float)lua::tonumber(L, 2) : 100.0f, range_sq = range * range;
    bool filter = lua::type(L, 3) == lua::TTABLE;
    lua::settop(L, 3);
    int n = 0;
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    uint32_t player = wow::getLocalPlayer();
    if (om && player) {
        Vec3 pp = wow::getUnitPosition(player);
        for (uint32_t cur = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET); cur != 0 && (cur & 1) == 0;
             cur = rd<uint32_t>(cur + 0x3C)) {
            if (!wow::isValidPtr(cur) || rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET) != TYPE_DYNAMICOBJECT) continue;
            uint32_t d = wow::getDescriptor(cur);
            if (!wow::isValidPtr(d)) continue;
            float x = rd<float>(d + DESC_DYN_POS), y = rd<float>(d + DESC_DYN_POS + 4), z = rd<float>(d + DESC_DYN_POS + 8);
            float dx = x - pp.x, dy = y - pp.y, dz = z - pp.z;
            if (dx * dx + dy * dy + dz * dz > range_sq) continue;
            uint32_t spell = rd<uint32_t>(d + DESC_DYN_SPELL);
            if (filter) {
                lua::pushnumber(L, spell);
                lua::gettable(L, 3);
                bool keep = lua::type(L, -1) != lua::TNIL;
                lua::pop(L, 1);
                if (!keep) continue;
            }
            n++;
            lua::pushnumber(L, n);
            lua::gettable(L, 1); // out[n]
            if (lua::type(L, -1) != lua::TTABLE) {
                lua::pop(L, 1);
                lua::pushnumber(L, n);
                lua::newtable(L);
                lua::settable(L, 1); // out[n] = {}
                lua::pushnumber(L, n);
                lua::gettable(L, 1);
            }
            char guid[24], caster[24];
            snprintf(guid, sizeof guid, "0x%016llX", (unsigned long long)rd<uint64_t>(cur + addr::OBJECT_GUID_OFFSET));
            snprintf(caster, sizeof caster, "0x%016llX", (unsigned long long)rd<uint64_t>(d + DESC_DYN_CASTER));
            setField(L, "guid", guid);
            setField(L, "caster", caster);
            setField(L, "spellId", spell);
            setField(L, "radius", rd<float>(d + DESC_DYN_RADIUS));
            setField(L, "x", x);
            setField(L, "y", y);
            setField(L, "z", z);
            setField(L, "facing", rd<float>(d + DESC_DYN_POS + 12));
            setField(L, "bytes", rd<uint32_t>(d + DESC_DYN_BYTES));
            lua::pop(L, 1);
        }
    }
    lua::settop(L, 0);
    lua::pushnumber(L, n);
    return 1;
}

// --- Game objects (0.9.59) --------------------------------------------------------------

// The game object's name from the client's object cache, "" when not known yet.
const char *goName(uint32_t obj) {
    static int ok = -1;
    if (ok < 0) ok = memcmp((const void *)FN_GO_GET_NAME, k_go_name, sizeof k_go_name) == 0;
    if (!ok) return "";
    uint32_t info = rd<uint32_t>(obj + GO_INFO);
    if (!wow::isValidPtr(info)) return "";
    uint32_t p = rd<uint32_t>(info + GO_INFO_NAME);
    return wow::isValidPtr(p) ? (const char *)(uintptr_t)p : "";
}

bool equalsFold(const char *a, const char *b) {
    for (;; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a, y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y) return false;
        if (!x) return true;
    }
}

// Filter at stack index f: a number (entry), a string (name, any case) or a table
// whose keys are entries or names (exact). Absent: everything.
bool goMatches(lua_State L, int f, uint32_t entry, const char *name) {
    int t = lua::type(L, f);
    if (t == lua::TNIL || t == lua::TNONE) return true;
    if (t == lua::TNUMBER) return (uint32_t)lua::tonumber(L, f) == entry;
    if (t == lua::TSTRING) return equalsFold(lua::tostring(L, f), name);
    if (t != lua::TTABLE) return true;
    lua::pushnumber(L, entry);
    lua::gettable(L, f);
    bool keep = lua::type(L, -1) != lua::TNIL;
    lua::pop(L, 1);
    if (keep || !*name) return keep;
    lua::pushstring(L, name);
    lua::gettable(L, f);
    keep = lua::type(L, -1) != lua::TNIL;
    lua::pop(L, 1);
    return keep;
}

// Fields of one game object into the table on top of the stack.
void goFields(lua_State L, uint32_t obj, uint32_t d, const char *name) {
    char guid[24];
    snprintf(guid, sizeof guid, "0x%016llX", (unsigned long long)rd<uint64_t>(obj + addr::OBJECT_GUID_OFFSET));
    setField(L, "guid", guid);
    setField(L, "entry", rd<uint32_t>(d + DESC_ENTRY));
    setField(L, "name", name);
    setField(L, "x", rd<float>(d + DESC_GO_POS));
    setField(L, "y", rd<float>(d + DESC_GO_POS + 4));
    setField(L, "z", rd<float>(d + DESC_GO_POS + 8));
    setField(L, "facing", rd<float>(d + DESC_GO_FACING));
    setField(L, "state", rd<uint32_t>(d + DESC_GO_STATE));
    setField(L, "flags", rd<uint32_t>(d + DESC_GO_FLAGS));
    setField(L, "dynFlags", rd<uint32_t>(d + DESC_GO_DYN_FLAGS));
    setField(L, "type", rd<uint32_t>(d + DESC_GO_TYPE));
    setField(L, "displayId", rd<uint32_t>(d + DESC_GO_DISPLAYID));
    setField(L, "animProgress", rd<uint32_t>(d + DESC_GO_ANIMPROGRESS));
    setField(L, "artKit", rd<uint32_t>(d + DESC_GO_ARTKIT));
    setField(L, "faction", rd<uint32_t>(d + DESC_GO_FACTION));
    setField(L, "level", rd<uint32_t>(d + DESC_GO_LEVEL));
}

// Walks the game objects within range of you that pass the filter at index f;
// for each, `each(obj, descriptor, name)`.
template <typename F> void forGameObjects(lua_State L, float range, int f, F each) {
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    uint32_t player = wow::getLocalPlayer();
    if (!om || !player) return;
    float range_sq = range * range;
    Vec3 pp = wow::getUnitPosition(player);
    for (uint32_t cur = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET); cur != 0 && (cur & 1) == 0;
         cur = rd<uint32_t>(cur + 0x3C)) {
        if (!wow::isValidPtr(cur) || rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET) != TYPE_GAMEOBJECT) continue;
        uint32_t d = wow::getDescriptor(cur);
        if (!wow::isValidPtr(d)) continue;
        float dx = rd<float>(d + DESC_GO_POS) - pp.x, dy = rd<float>(d + DESC_GO_POS + 4) - pp.y,
              dz = rd<float>(d + DESC_GO_POS + 8) - pp.z;
        if (dx * dx + dy * dy + dz * dz > range_sq) continue;
        const char *name = goName(cur);
        if (!goMatches(L, f, rd<uint32_t>(d + DESC_ENTRY), name)) continue;
        each(cur, d, name);
    }
}

// DP_GetGameObjects([range [, filter]]) -> { { guid, entry, name, x, y, z, facing, state,
// flags, dynFlags, type, displayId, animProgress, artKit, faction, level }, ... }
// range: yards from you (default 100). filter: entry, name, or a table of entries / names.
int __fastcall luaGetGameObjects(lua_State L) {
    float range = lua::isnumber(L, 1) ? (float)lua::tonumber(L, 1) : 100.0f;
    lua::settop(L, 2);
    lua::newtable(L); // 3
    int n = 0;
    forGameObjects(L, range, 2, [&](uint32_t obj, uint32_t d, const char *name) {
        lua::pushnumber(L, ++n);
        lua::newtable(L);
        goFields(L, obj, d, name);
        lua::settable(L, 3);
    });
    return 1;
}

// DP_ScanGameObjects(out [, range [, filter]]) -> n: the same into out[1..n], reusing
// the tables already there (like DP_ScanAreaEffects); entries past n are left as they are.
int __fastcall luaScanGameObjects(lua_State L) {
    if (lua::type(L, 1) != lua::TTABLE) {
        lua::error(L, "Usage: DP_ScanGameObjects(out [, range [, filter]]) -> n");
        return 0;
    }
    float range = lua::isnumber(L, 2) ? (float)lua::tonumber(L, 2) : 100.0f;
    lua::settop(L, 3);
    int n = 0;
    forGameObjects(L, range, 3, [&](uint32_t obj, uint32_t d, const char *name) {
        n++;
        lua::pushnumber(L, n);
        lua::gettable(L, 1);
        if (lua::type(L, -1) != lua::TTABLE) {
            lua::pop(L, 1);
            lua::pushnumber(L, n);
            lua::newtable(L);
            lua::settable(L, 1);
            lua::pushnumber(L, n);
            lua::gettable(L, 1);
        }
        goFields(L, obj, d, name);
        lua::pop(L, 1);
    });
    lua::settop(L, 0);
    lua::pushnumber(L, n);
    return 1;
}

int __fastcall luaSpawnModel(lua_State L) {
    if (!lua::isstring(L, 1) || !lua::isnumber(L, 2) || !lua::isnumber(L, 3) || !lua::isnumber(L, 4)) {
        lua::error(L, "Usage: DP_SpawnModel(path, x, y, z [, facing])");
        return 0;
    }
    const char *path = lua::tostring(L, 1);
    Vec3 p = {argf(L, 2, 0), argf(L, 3, 0), argf(L, 4, 0)};
    int reason = -1;
    int id = spawn(path, p, argf(L, 5, 0), callerAddon(L), &reason);
    // 0.9.30: for generated shapes and rings spawned at a fixed spot (not at
    // 0,0,0 to be attached), the z given vs the ground under it (first 40).
    static int flat_logged;
    if (id && flat_logged < 40 && startsWithNoCase(path, "Spells\\DPRing") && (p.x != 0 || p.y != 0)) {
        flat_logged++;
        float gh = 0;
        if (groundHeight(p.x, p.y, p.z, &gh))
            log_write("models: flat model %s at %.1f, %.1f: z given %.2f, ground %.2f (%+.2f)", path, (double)p.x,
                      (double)p.y, (double)p.z, (double)gh, (double)(p.z - gh));
        else
            log_write("models: flat model %s at %.1f, %.1f: z given %.2f, no ground found", path, (double)p.x,
                      (double)p.y, (double)p.z);
    }
    if (!id) return pushRefused(L, reason);
    lua::pushnumber(L, id);
    return 1;
}

int __fastcall luaSetModelPosition(lua_State L) {
    Model *m = findModel((int)argf(L, 1, 0));
    if (!m || !lua::isnumber(L, 2) || !lua::isnumber(L, 3) || !lua::isnumber(L, 4)) return 0;
    if (m->icon) { // 1.2: above that point, drawn there by the next update
        const Vec3 p = {argf(L, 2, 0), argf(L, 3, 0), argf(L, 4, 0)};
        if (finitePoint(p)) m->attach = 0, m->anchor = worldicon::POINT, m->at = p, m->map = wow::getMapId();
        return 0;
    }
    m->attach = 0;
    m->pos = Vec3{argf(L, 2, 0), argf(L, 3, 0), argf(L, 4, 0)};
    m->facing = argf(L, 5, m->facing);
    m->map = wow::getMapId();
    float pos[3] = {m->pos.x, m->pos.y, m->pos.z};
    if (m->entity) setPosition(m->entity, pos, m->facing);
    return 0;
}

// -> 1 | nil, "no model" (unknown id) | nil, "no unit" (a unit given that the client
// doesn't know: the model is left detached, as before 0.9.58)
int __fastcall luaAttachModel(lua_State L) {
    Model *m = findModel((int)argf(L, 1, 0));
    if (!m) {
        lua::pushnil(L);
        lua::pushstring(L, "no model");
        return 2;
    }
    bool want = lua::isstring(L, 2);
    if (m->icon) { // 1.2: above that unit or game object; nil: it stays where it is
        if (lua::isnumber(L, 3)) m->ispec.height = argf(L, 3, 0), worldicon::normalize(m->ispec);
        const uint64_t guid = want ? resolveUnit(lua::tostring(L, 2)) : 0;
        worldicon::Anchor a;
        if (want && !iconTarget(guid, &a)) {
            lua::pushnil(L);
            lua::pushstring(L, "no unit");
            return 2;
        }
        if (want) setIconTarget(*m, guid, a);
        else if (m->attach) m->attach = 0, m->anchor = worldicon::POINT, m->at = m->pos, m->at.z -= iconBottom(*m, m->pos);
        lua::pushnumber(L, 1);
        return 1;
    }
    m->attach = want ? resolveUnit(lua::tostring(L, 2)) : 0;
    m->z_offset = argf(L, 3, 0);
    m->follow_facing = lua::isnumber(L, 4) ? argf(L, 4, 0) != 0 : lua::toboolean(L, 4);
    if (want && !m->attach) {
        lua::pushnil(L);
        lua::pushstring(L, "no unit");
        return 2;
    }
    lua::pushnumber(L, 1);
    return 1;
}

int __fastcall luaRemoveModel(lua_State L) {
    if (Model *m = findModel((int)argf(L, 1, 0))) freeModel(*m);
    return 0;
}

int __fastcall luaRemoveAllModels(lua_State L) {
    removeAll();
    return 0;
}

// -> 1, drawn (1 | nil), respawnIn (s), culls | nil. Not drawn with respawnIn 0: about
// to be made (at most CREATES_PER_FRAME a frame) or on another map.
int __fastcall luaModelExists(lua_State L) {
    const Model *m = findModel((int)argf(L, 1, 0));
    if (!m) {
        lua::pushnil(L);
        return 1;
    }
    lua::pushnumber(L, 1);
    if (m->entity) lua::pushnumber(L, 1);
    else lua::pushnil(L);
    int32_t wait = m->entity ? 0 : (int32_t)(m->retry_at - GetTickCount());
    lua::pushnumber(L, wait > 0 ? wait / 1000.0 : 0.0);
    lua::pushnumber(L, m->culls_total);
    return 4;
}

uint32_t channel(lua_State L, int i, float def) {
    float v = argf(L, i, def);
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    return (uint32_t)(v * 255.0f + 0.5f);
}

int __fastcall luaRingModelPath(lua_State L) {
    float radius = argf(L, 1, 0);
    if (radius < MIN_RING) radius = MIN_RING;
    if (radius > MAX_RING) radius = MAX_RING;
    uint32_t rgba = channel(L, 2, 1) << 24 | channel(L, 3, 1) << 16 | channel(L, 4, 1) << 8 | channel(L, 5, 1);
    char path[64];
    ringPath(path, sizeof path, radius, rgba);
    lua::pushstring(L, path);
    return 1;
}

// DP_DRingModelPath(front, back, r, g, b [, a]): radius `front` ahead of the model's
// facing, `back` behind (0 to front). Spawn it facing like the unit, or attach with followFacing.
int __fastcall luaDRingModelPath(lua_State L) {
    float front = argf(L, 1, 0), back = argf(L, 2, 0);
    if (front < MIN_RING) front = MIN_RING;
    if (front > MAX_RING) front = MAX_RING;
    if (back < 0) back = 0;
    if (back > front) back = front;
    uint32_t rgba = channel(L, 3, 1) << 24 | channel(L, 4, 1) << 16 | channel(L, 5, 1) << 8 | channel(L, 6, 1);
    char path[80];
    dRingPath(path, sizeof path, front, back, rgba);
    lua::pushstring(L, path);
    return 1;
}

// DP_GetNearbyCreatures(range [, unit]) -> { guid, ... }, ok: the creatures (type unit:
// NPCs, pets, guardians, mind-controlled creatures; never players, you included) within
// range yards (default 50) of you, or of unit (token or GUID string, 1.0). ok: true
// without unit or when unit was found; false when unit was given but not found (the
// scan is then centred on you) or out of the world (empty table). The centre unit, if
// a creature, is in the result (distance 0); your own body is not (a player).
int __fastcall luaGetNearbyCreatures(lua_State L) {
    int unit_type = lua::type(L, 2);
    bool given = unit_type != lua::TNIL && unit_type != lua::TNONE;
    lua::newtable(L);
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    uint32_t player = wow::getLocalPlayer();
    if (!om || !player) {
        lua::pushboolean(L, false);
        return 2;
    }
    float range = argf(L, 1, 50), range_sq = range * range;
    Vec3 pp;
    bool ok = unitarg::centre(given, given ? argUnit(L, 2) : 0, [](uint64_t g, Vec3 *o) { return unitPosition(g, o); },
                              wow::getUnitPosition(player), &pp);
    int n = 0;
    for (uint32_t cur = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET); cur != 0 && (cur & 1) == 0;
         cur = rd<uint32_t>(cur + 0x3C)) {
        if (!wow::isValidPtr(cur) || rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET) != TYPE_UNIT) continue;
        Vec3 p = wow::getUnitPosition(cur);
        float dx = p.x - pp.x, dy = p.y - pp.y, dz = p.z - pp.z;
        if (dx * dx + dy * dy + dz * dz > range_sq) continue;
        char guid[24];
        snprintf(guid, sizeof guid, "0x%016llX", (unsigned long long)rd<uint64_t>(cur + addr::OBJECT_GUID_OFFSET));
        lua::pushnumber(L, ++n);
        lua::pushstring(L, guid);
        lua::settable(L, -3);
    }
    lua::pushboolean(L, ok);
    return 2;
}

// --- DP_ScanCreatures (0.9.64) -----------------------------------------------------------

// Unit update fields (index after OBJECT_END = 6, x 4): UNIT_FIELD_HEALTH 0x10,
// UNIT_FIELD_MAXHEALTH 0x16, UNIT_FIELD_FLAGS 0x28, UNIT_DYNAMIC_FLAGS 0x89.
constexpr uintptr_t DESC_UNIT_MAXHEALTH = 0x1C * 4, DESC_UNIT_FLAGS = 0x2E * 4;
constexpr uint32_t UNIT_FLAG_IN_COMBAT = 0x80000; // what UnitAffectingCombat reads
constexpr uint32_t UNIT_DYNFLAG_DEAD = 0x20;

constexpr int SCAN_VERSION = 2; // DP_GetModelStats().scanVersion: 2 = entry, target, facing, entries in the filter

struct ClientApi { // lua.h's functions, as scan_lua.h wants them
    static int type(lua_State L, int i) { return lua::type(L, i); }
    static int next(lua_State L, int i) { return lua::next(L, i); }
    static double tonumber(lua_State L, int i) { return lua::tonumber(L, i); }
    static const char *tostring(lua_State L, int i) { return lua::tostring(L, i); }
    static void settop(lua_State L, int i) { lua::settop(L, i); }
    static void pushnil(lua_State L) { lua::pushnil(L); }
    static void pushboolean(lua_State L, bool b) { lua::pushboolean(L, b); }
    static void pushnumber(lua_State L, double v) { lua::pushnumber(L, v); }
    static void pushstring(lua_State L, const char *s) { lua::pushstring(L, s); }
    static void newtable(lua_State L) { lua::newtable(L); }
    static void gettable(lua_State L, int i) { lua::gettable(L, i); }
    static void settable(lua_State L, int i) { lua::settable(L, i); }
};
scanlua::Filter g_scan_filter;

// DP_ScanCreatures(out [, range [, names]]) -> n: the creatures (NPCs) within range yards
// of you (default 50, as DP_GetNearbyCreatures) into out[1..n] = { guid, name, dead,
// combat, hp, hpMax, x, y, z }, reusing the tables already there (like
// DP_ScanGameObjects); entries past n are left as they are. 1.3: and entry (the creature's
// number, from its fields), target ("0x..." GUID as DP_UnitTarget, nil without one) and facing
// (the one its model shows, radians 0..2 pi, 0 = +x; docs/facing-marks.md). names: a table whose
// keys are creature names (exact) or, 1.3, entries (numbers); others are skipped, compared in C
// before anything is pushed (no string is made for a creature not listed). A bad argument
// returns 0.
int __fastcall luaScanCreatures(lua_State L) {
    int range_type = lua::type(L, 2), names_type = lua::type(L, 3);
    bool bad = lua::type(L, 1) != lua::TTABLE ||
               (range_type != lua::TNIL && range_type != lua::TNONE && range_type != lua::TNUMBER) ||
               (names_type != lua::TNIL && names_type != lua::TNONE && names_type != lua::TTABLE);
    float range = range_type == lua::TNUMBER ? (float)lua::tonumber(L, 2) : 50.0f, range_sq = range * range;
    bool filter = names_type == lua::TTABLE;
    lua::settop(L, 3);
    int n = 0;
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    uint32_t player = wow::getLocalPlayer();
    if (!bad && om && player) {
        if (filter) g_scan_filter.read<ClientApi>(L, 3);
        Vec3 pp = wow::getUnitPosition(player);
        for (uint32_t cur = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET); cur != 0 && (cur & 1) == 0;
             cur = rd<uint32_t>(cur + 0x3C)) {
            if (!wow::isValidPtr(cur) || rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET) != TYPE_UNIT) continue;
            uint32_t d = wow::getDescriptor(cur);
            if (!wow::isValidPtr(d)) continue;
            Vec3 p = wow::getUnitPosition(cur);
            float dx = p.x - pp.x, dy = p.y - pp.y, dz = p.z - pp.z;
            if (dx * dx + dy * dy + dz * dz > range_sq) continue;
            scanlua::Creature c;
            c.name = wow::getNameByObject(cur);
            c.entry = rd<uint32_t>(d + DESC_ENTRY);
            if (filter && !g_scan_filter.hasEntry(c.entry) && !g_scan_filter.hasName(c.name)) continue;
            c.guid = rd<uint64_t>(cur + addr::OBJECT_GUID_OFFSET);
            c.target = rd<uint64_t>(d + DESC_UNIT_TARGET);
            c.hp = rd<uint32_t>(d + DESC_UNIT_HEALTH);
            c.hpMax = rd<uint32_t>(d + DESC_UNIT_MAXHEALTH);
            c.dead = c.hp == 0 || (rd<uint32_t>(d + addr::DESC_UNIT_DYNAMIC_FLAGS) & UNIT_DYNFLAG_DEAD) != 0;
            c.combat = (rd<uint32_t>(d + DESC_UNIT_FLAGS) & UNIT_FLAG_IN_COMBAT) != 0;
            c.x = p.x, c.y = p.y, c.z = p.z;
            c.facing = facing::normalize(fn<float(__thiscall *)(uint32_t)>(FN_UNIT_SHOWN_FACING)(cur));
            scanlua::pushCreature<ClientApi>(L, ++n, c);
        }
        g_scan_filter.clear(); // no pointer into the table kept past the call
    }
    lua::settop(L, 0);
    lua::pushnumber(L, n);
    return 1;
}

// DP_GetRaidTargets(out) -> n (1.3): who wears each raid target icon, in one call: out[1..8] =
// "0x..." GUID, in GetRaidTargetIndex's order (1 star ... 8 skull), or false; n icons are worn.
// It reads the 8 GUIDs GetRaidTargetIndex (0x4BB4B0, through 0x4BB190) searches, as they are: a
// GUID stays there whatever became of the unit, until the server or the client clears it
// (MSG_RAID_TARGET_UPDATE 0x4BA220, leaving the group 0x4BA550, login 0x4BA0B0). out not a table: 0.
int __fastcall luaGetRaidTargets(lua_State L) {
    return scanlua::raidTargets<ClientApi>(L, (const uint64_t *)RAID_TARGETS);
}

// DP_UnitLevel(unit or GUID): the level the server sent. The client's UnitLevel
// returns -1 ("??") for units 10+ levels above you; the descriptor has the real one.
int __fastcall luaUnitLevel(lua_State L) {
    if (!lua::isstring(L, 1)) return 0;
    uint32_t obj = wow::getObjectByGUID(resolveUnit(lua::tostring(L, 1)));
    if (!obj) return 0;
    uint32_t type = rd<uint32_t>(obj + addr::OBJECT_TYPE_OFFSET);
    uint32_t d = wow::getDescriptor(obj);
    if ((type != TYPE_UNIT && type != 4) || !wow::isValidPtr(d)) return 0;
    lua::pushnumber(L, rd<uint32_t>(d + DESC_UNIT_LEVEL));
    return 1;
}

// DP_UnitTarget(unit or GUID) -> "0x..." GUID of its target, or nil: the
// target the server sent in the unit's update fields, for any unit the client
// knows (no need for anyone to target it). nil: unknown or despawned GUID, not
// a unit, or no target.
int __fastcall luaUnitTarget(lua_State L) {
    if (!lua::isstring(L, 1)) return 0;
    uint32_t obj = wow::getObjectByGUID(resolveUnit(lua::tostring(L, 1)));
    if (!obj) return 0;
    uint32_t type = rd<uint32_t>(obj + addr::OBJECT_TYPE_OFFSET);
    uint32_t d = wow::getDescriptor(obj);
    if ((type != TYPE_UNIT && type != 4) || !wow::isValidPtr(d)) return 0;
    uint64_t target = rd<uint64_t>(d + DESC_UNIT_TARGET);
    if (!target) return 0;
    char guid[24];
    snprintf(guid, sizeof guid, "0x%016llX", (unsigned long long)target);
    lua::pushstring(L, guid);
    return 1;
}

// DP_GetModelStats() -> { models, drawn, groundShapes, created, culled, respawned,
//   deferred, slowUpdates, lastUpdateMs, maxUpdateMs } (0.9.29)
int __fastcall luaGetModelStats(lua_State L) {
    int alive = 0, drawn = 0;
    for (const Model &m : usedSlots())
        if (m.id) alive++, drawn += m.entity != nullptr;
    lua::newtable(L);
    setField(L, "models", (double)alive);
    setField(L, "drawn", (double)drawn);
    // 0.9.31: ground shape files: in use, waiting to be freed, made and freed this
    // session, bytes held; and the game's used address space (MB), to watch the
    // client's own model cache in a long test.
    int live = 0, waiting = 0;
    double bytes = 0;
    EnterCriticalSection(&g_files_lock);
    for (const Draped &d : g_draped) {
        if (startsWithNoCase(d.path.c_str(), worldicon::PREFIX)) continue; // 1.2: icons
        if (d.refs > 0) live++;
        else waiting++;
        bytes += (double)(d.file->end - d.file->data);
    }
    LeaveCriticalSection(&g_files_lock);
    setField(L, "groundShapes", (double)live);
    setField(L, "groundShapesWaiting", (double)waiting);
    setField(L, "groundShapesMade", (double)g_draped_serial);
    setField(L, "groundShapesFreed", (double)g_draped_freed);
    setField(L, "groundShapeKB", bytes / 1024.0);
    // Attached ground shapes (DP_AttachGroundShape): fits made again, and not made (no
    // room, entity refused); ground rays cast and answered from the cache.
    setField(L, "groundRefits", (double)g_ustats.refits);
    setField(L, "groundRefitMisses", (double)g_ustats.refit_misses);
    setField(L, "groundRaysCast", (double)g_ground.stats.cast);
    setField(L, "groundRaysCached", (double)g_ground.stats.cached);
    setField(L, "groundCacheCells", (double)g_ground.cells.size());
    // 0.9.64: fits that kept their file (same heights), fits cut short by the frame's ray
    // budget (made on a later frame), rays not cast for that, DP_UpdateGroundShape
    // changes, flat meshes built and reused.
    setField(L, "groundRefitsSame", (double)g_ustats.refits_same);
    setField(L, "groundFitsPending", (double)g_ustats.fits_pending);
    setField(L, "groundRaysRefused", (double)g_ground.stats.refused);
    // 1.1: the rays under the edges (cast, answered by their cache), drapeVersion 2.
    setField(L, "groundEdgeRaysCast", (double)g_edge_ground.stats.cast);
    setField(L, "groundEdgeRaysCached", (double)g_edge_ground.stats.cached);
    setField(L, "drapeVersion", (double)DRAPE_VERSION);
    // 1.1 (drapeVersion 3): ground shapes still shown flat (never fitted), fits cut short
    // PENDING_TURNS times in a row and sent behind the others, the update's time before its
    // fits (last frame with fits waiting, and the worst).
    int flat = 0;
    for (const Model &m : usedSlots()) flat += m.id && m.drape && !m.fitted;
    setField(L, "groundShapesFlat", (double)flat);
    setField(L, "groundFitsYielded", (double)g_ustats.fits_yielded);
    setField(L, "preFitMs", g_ustats.pre_fit_ms);
    setField(L, "preFitMaxMs", g_ustats.pre_fit_max_ms);
    setField(L, "groundUpdates", (double)g_ustats.updates);
    setField(L, "groundMeshesBuilt", (double)g_flat_built);
    setField(L, "groundMeshesReused", (double)g_flat_hits);
    // 1.1: line of sight shapes: fits with all their radii found, rays cast for them, fits
    // that cast none (all from the cache), computations cut short by the frame's ray
    // budget (made on a later frame), time spent on them (ms, rays and their ground),
    // radii kept (LRU entries, at most 256).
    setField(L, "losFits", (double)g_los.stats.fits);
    setField(L, "losRays", (double)g_los.stats.rays);
    setField(L, "losCacheHits", (double)g_los.stats.cacheHits);
    setField(L, "losPending", (double)g_los.stats.pending);
    setField(L, "losMs", g_los.stats.ms);
    setField(L, "losCacheEntries", (double)g_los.e.size());
    // 1.1 merge: merged ground shapes alive, fits cut, cuts alone (a shape of the group near
    // it changed) that made a new file or found the same cut, shapes waiting for one, time
    // spent cutting (ms), cuts not safe to draw; shapes marked to be cut again, shapes that
    // told their group as they settled (shapemerge_group.h).
    const int waiting_cut = g_group.waiting();
    setField(L, "mergeShapes", (double)g_group.list.size());
    setField(L, "mergeCuts", (double)g_ustats.merge_cuts);
    setField(L, "mergeRecuts", (double)g_ustats.merge_recuts);
    setField(L, "mergeRecutsSame", (double)g_ustats.merge_same);
    setField(L, "mergeWaiting", (double)waiting_cut);
    setField(L, "mergeMs", g_ustats.merge_ms);
    setField(L, "mergeWhole", (double)g_ustats.merge_whole);
    setField(L, "mergeMarks", (double)g_group.marks);
    setField(L, "mergeSettles", (double)g_group.settles);
    setField(L, "mergeVersion", (double)MERGE_VERSION);
    setField(L, "mergeFades", (double)g_ustats.merge_fades);
    setField(L, "fadeVersion", (double)FADE_VERSION);
    // 1.2: icons alive; iconVersion 1 since DP_SpawnIcon (absent before).
    int icons = 0;
    for (const Model &m : usedSlots()) icons += m.id && m.icon;
    setField(L, "icons", (double)icons);
    setField(L, "iconVersion", (double)ICON_VERSION);
    setField(L, "scanVersion", (double)SCAN_VERSION); // 1.3
    // 1.2: ground shapes alive with an icon in them, specs whose icon was not found;
    // shapeIconVersion 1 since spec.icon (absent before).
    int shape_icons = 0;
    for (const Model &m : usedSlots()) shape_icons += m.id && m.drape && ringmodel::hasIcon(m.spec);
    setField(L, "shapeIcons", (double)shape_icons);
    setField(L, "shapeIconsMissing", (double)g_ustats.shape_icons_missing);
    setField(L, "shapeIconVersion", (double)SHAPE_ICON_VERSION);
    setField(L, "generatedFiles", (double)g_generated_count);
    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) setField(L, "addressSpaceMB", (double)(ms.ullTotalVirtual - ms.ullAvailVirtual) / 1048576.0);
    setField(L, "created", (double)g_ustats.created);
    setField(L, "culled", (double)g_ustats.culled);
    setField(L, "respawned", (double)g_ustats.respawned);
    setField(L, "deferred", (double)g_ustats.deferred);
    setField(L, "slowUpdates", (double)g_ustats.slow);
    setField(L, "lastUpdateMs", g_ustats.last_ms);
    setField(L, "maxUpdateMs", g_ustats.max_ms);
    // 0.9.58: the pool, refusals since the game started, models by addon.
    setField(L, "capacity", (double)g_pool.capacity);
    setField(L, "addonCap", (double)g_pool.addonCap());
    setField(L, "peak", (double)g_pool.peak);
    lua::pushstring(L, "refusals");
    lua::newtable(L);
    for (int r = 0; r < modelpool::R_COUNT; r++) setField(L, modelpool::reasonText(r), (double)g_pool.refusals[r]);
    lua::settable(L, -3);
    int adrawn[modelpool::ADDONS] = {};
    for (const Model &m : usedSlots())
        if (m.id && m.entity && m.addon >= 0) adrawn[m.addon]++;
    lua::pushstring(L, "byAddon");
    lua::newtable(L);
    for (int i = 0; i < g_pool.n; i++) {
        const modelpool::Addon &a = g_pool.a[i];
        lua::pushstring(L, a.name);
        lua::newtable(L);
        setField(L, "models", (double)a.models);
        setField(L, "drawn", (double)adrawn[i]);
        setField(L, "refused", (double)a.refused);
        setField(L, "spawned", (double)a.spawned);
        lua::settable(L, -3);
    }
    lua::settable(L, -3);
    return 1;
}

// x, y, z, facing (radians, 0 = +x), bounding radius (yards, scaled), collision height
// (1.1, yards: where the server's line of sight starts and ends; 2 when unknown)
int __fastcall luaUnitWorldPosition(lua_State L) {
    Vec3 p;
    float facing = 0, bounding = 0;
    uint64_t guid = argUnit(L, 1);
    if (!unitPosition(guid, &p, &facing, &bounding)) return 0;
    lua::pushnumber(L, p.x);
    lua::pushnumber(L, p.y);
    lua::pushnumber(L, p.z);
    lua::pushnumber(L, facing);
    lua::pushnumber(L, bounding);
    lua::pushnumber(L, collisionHeight(wow::getObjectByGUID(guid)));
    return 6;
}

// 1.1: a flags argument (default: as the server's aggro line of sight).
uint32_t argFlags(lua_State L, int i) {
    return lua::isnumber(L, i) ? (uint32_t)clampf((float)lua::tonumber(L, i), 0, 16777215.0f) : ringmodel::LOS_DEFAULT_FLAGS;
}

// visible, fraction and the hit point of a tested segment; nil, reason when not tested.
int pushSight(lua_State L, const float *a, const float *b, uint32_t flags) {
    float f = 1.0f, hit[3] = {b[0], b[1], b[2]};
    int r = worldIntersect(a, b, flags, &f, hit);
    if (r < 0) {
        float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
        lua::pushnil(L);
        lua::pushstring(L, !(flags & ringmodel::LOS_ALLOWED_FLAGS) ? "bad flags"
                           : dx * dx + dy * dy + dz * dz > losradii::MAX_SEGMENT * losradii::MAX_SEGMENT ? "too long"
                                                                                                         : "bad segment");
        return 2;
    }
    lua::pushboolean(L, r == 0);
    lua::pushnumber(L, r == 0 ? 1.0f : f);
    for (int i = 0; i < 3; i++) lua::pushnumber(L, hit[i]);
    return 5;
}

// DP_LineOfSight(x1, y1, z1, x2, y2, z2 [, flags]) -> visible, fraction, hx, hy, hz (1.1):
// CWorld::Intersect from point 1 to point 2. visible true: fraction 1, the end point; false:
// where along the segment (0..1) and the hit point. flags: default 0x100011 (M2 and WMO
// collision, entities: the server's aggro line of sight, no terrain); 0x100111 adds the
// terrain. Only 0x120133's bits are used. nil, "too long" (over 150 yards), "bad segment"
// (under 0.01 yard, not a number), "bad flags", "not in game".
int __fastcall luaLineOfSight(lua_State L) {
    for (int i = 1; i <= 6; i++)
        if (!lua::isnumber(L, i)) {
            lua::error(L, "Usage: DP_LineOfSight(x1, y1, z1, x2, y2, z2 [, flags]) -> visible, fraction, hx, hy, hz");
            return 0;
        }
    if (!wow::isInGame()) {
        lua::pushnil(L);
        lua::pushstring(L, "not in game");
        return 2;
    }
    float a[3] = {argf(L, 1, 0), argf(L, 2, 0), argf(L, 3, 0)}, b[3] = {argf(L, 4, 0), argf(L, 5, 0), argf(L, 6, 0)};
    return pushSight(L, a, b, argFlags(L, 7));
}

// DP_UnitLineOfSight(unitA, unitB [, flags]) -> visible, fraction (1.1): from A's head to
// B's head (z + collision height each), as the server's aggro test (a mob A sees a player
// B). Units: tokens or "0x..." GUIDs. The same spot: visible. nil, reason: "no unit",
// "too long" (over 150 yards).
int __fastcall luaUnitLineOfSight(lua_State L) {
    if (!lua::isstring(L, 1) || !lua::isstring(L, 2)) {
        lua::error(L, "Usage: DP_UnitLineOfSight(unitA, unitB [, flags]) -> visible, fraction");
        return 0;
    }
    uint64_t ga = argUnit(L, 1), gb = argUnit(L, 2);
    Vec3 pa, pb;
    if (!wow::isInGame() || !ga || !gb || !unitPosition(ga, &pa) || !unitPosition(gb, &pb)) {
        lua::pushnil(L);
        lua::pushstring(L, "no unit");
        return 2;
    }
    float a[3] = {pa.x, pa.y, pa.z + collisionHeight(wow::getObjectByGUID(ga))};
    float b[3] = {pb.x, pb.y, pb.z + collisionHeight(wow::getObjectByGUID(gb))};
    float dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
    if (dx * dx + dy * dy + dz * dz < 0.0001f) { // the server: the same point is in sight
        lua::pushboolean(L, true);
        lua::pushnumber(L, 1);
        return 2;
    }
    int n = pushSight(L, a, b, argFlags(L, 3));
    if (n == 5) lua::pop(L, 3); // keep visible, fraction
    return 2;
}

// --- Hooks (only when world markers does not already own them) --------------------------------

typedef void(__fastcall *WorldUpdateFn)(uint32_t);
WorldUpdateFn o_worldUpdate;
void __fastcall worldUpdateDetour(uint32_t frame) {
    models::onWorldUpdate();
    o_worldUpdate(frame);
}
typedef void(__stdcall *WorldCleanupFn)();
WorldCleanupFn o_worldCleanup;
void __stdcall worldCleanupDetour() {
    models::onWorldCleanup();
    o_worldCleanup();
}

// --- Hitbox selection circle ---------------------------------------------------------------

typedef void(__fastcall *RenderCircleFn)(uint32_t unit, int edx);
RenderCircleFn o_renderCircle;

// The circle with a tip (setting circle_facing): its file and texture are made once, then kept.
constexpr const char *TIP_PATH = "Spells\\DPRingTip.blp";
constexpr uint32_t CIRCLE_TEXTURE = 0xC4DAC4; // the game's UnitSelectTexture, what 0x614E00 binds
EmbeddedFile *g_tip_file;                     // under g_files_lock
uint32_t g_tip_texture;
bool g_tip_tried;

bool makeTip() {
    if (g_tip_tried) return g_tip_texture != 0;
    g_tip_tried = true;
    const int64_t t0 = timing::now();
    const std::vector<uint8_t> d = readGameFile("Textures\\UnitSelectTexture.blp");
    uint32_t w = 0, h = 0;
    const std::vector<uint8_t> alpha = iconblp::luminance(d.data(), d.size(), &w, &h); // white: its light is its alpha
    const circletip::Profile p = circletip::profile(alpha, w, h);
    EmbeddedFile *f = p.ok ? keep(TIP_PATH, circletip::texture(p)) : nullptr;
    if (f) {
        EnterCriticalSection(&g_files_lock);
        g_tip_file = f;
        LeaveCriticalSection(&g_files_lock);
        // As the game makes its own (0x614773): the flags, a status object, the texture.
        uint32_t flags = 0, status[5] = {0x7FFA10, 8, 0, 0, 0};
        status[2] = (uint32_t)(uintptr_t)&status[2], status[3] = status[2] | 1;
        fn<uint32_t(__thiscall *)(uint32_t *, int, int, int, int, int, int, int, int)>(0x58A980)(&flags, 1, 0, 0, 0, 0, 0, 1, 0);
        g_tip_texture = fn<uint32_t(__fastcall *)(const char *, uint32_t *, uint32_t, int, int)>(0x449D90)(TIP_PATH, status, flags, 1, 0);
        fn<void(__thiscall *)(uint32_t *)>(0x419E30)(status);
    }
    if (g_tip_texture)
        LOG("models: circle_facing: the target circle's texture made in %.1f ms", timing::msSince(t0));
    else
        LOG("models: circle_facing: the game's circle kept: UnitSelectTexture.blp (%u bytes) %s", (unsigned)d.size(),
            p.ok ? "gave no texture" : "is not the client's crescent");
    return g_tip_texture != 0;
}

// CGUnit_C::RenderSelectionCircle (0x608E00) again, with the circle that has a tip.
bool drawTip(uint32_t unit) {
    uint32_t *const slot = (uint32_t *)(uintptr_t)CIRCLE_TEXTURE, own = *slot;
    const uint32_t d = wow::getDescriptor(unit);
    if (!own || !wow::isValidPtr(d) || !makeTip()) return false;
    const uint32_t vt = rd<uint32_t>(unit);
    Vec3 p;
    uint32_t colour = 0;
    fn<Vec3 *(__thiscall *)(uint32_t, Vec3 *)>(rd<uint32_t>(vt + 0x14))(unit, &p); // in the world, on a boat too
    fn<void(__thiscall *)(uint32_t, uint32_t *)>(rd<uint32_t>(vt + 0x2C))(unit, &colour);
    const float facing = fn<float(__thiscall *)(uint32_t)>(FN_UNIT_SHOWN_FACING)(unit);
    const float r = rd<float>(unit + UNIT_SELECTION_RADIUS) * rd<float>(d + addr::DESC_SCALE_X), s = r * circletip::EXTENT;
    const float box[6] = {p.x - s, p.y - s, p.z - r, p.x + s, p.y + s, p.z + r}; // as high as the game's: so is the fade
    float turn[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const float up[3] = {0, 0, 1};
    // The game turns it by minus the direction from the camera to the unit: the bright side faces the camera.
    fn<void(__thiscall *)(float *, float, const float *, int)>(0x7BDD60)(turn, 3.14159265f - facing, up, 1);
    fn<void(__cdecl *)()>(0x589F40)(); // the render state, pushed
    *slot = g_tip_texture;
    fn<void(__fastcall *)(uint32_t)>(0x614E00)(unit);
    *slot = own;
    fn<void(__fastcall *)(const float *, uint32_t *, const float *, float, uint32_t)>(0x6D7330)(box, &colour, turn, 0.5f, 0x200122);
    fn<void(__cdecl *)()>(0x589F50)(); // popped
    return true;
}

void drawCircle(uint32_t unit, int edx) {
    if (!g_circle_facing || !drawTip(unit)) o_renderCircle(unit, edx);
}

void __fastcall renderCircleDetour(uint32_t unit, int edx) {
    int mode = g_hitbox_circle;
    uint32_t d = mode ? wow::getDescriptor(unit) : 0;
    if (!wow::isValidPtr(d)) return drawCircle(unit, edx);
    float hitbox = rd<float>(d + (mode == 2 ? addr::DESC_UNIT_BOUNDING_RADIUS : addr::DESC_UNIT_COMBAT_REACH));
    float scale = rd<float>(d + addr::DESC_SCALE_X);
    // Unset or odd values: keep the game's circle.
    if (!(hitbox > 0.05f && hitbox < 200.0f) || !(scale > 0.01f && scale < 100.0f)) return drawCircle(unit, edx);
    float *radius = (float *)(uintptr_t)(unit + UNIT_SELECTION_RADIUS);
    float saved = *radius;
    *radius = hitbox / scale; // the field values are already scaled; the game multiplies by scale again
    drawCircle(unit, edx);
    *radius = saved;
}

} // namespace

volatile int g_hitbox_circle = 1;
volatile bool g_circle_facing;
void setCircleFacing(bool on) {
    g_circle_facing = on;
    if (on) makeTip(); // now, in the click, and not in the next target's first frame
}

const EmbeddedFile *findGeneratedFile(const char *path) {
    if (!g_module_active[MOD_MODELS] || path == nullptr || !startsWithNoCase(path, "Spells\\DPRing")) return nullptr;
    const EmbeddedFile *out = nullptr;
    EnterCriticalSection(&g_files_lock);
    if (equalsNoCase(path, ringmodel::TEXTURE_PATH)) {
        if (!g_texture.data) {
            if (EmbeddedFile *f = keep(ringmodel::TEXTURE_PATH, ringmodel::ringTexture())) g_texture = *f;
        }
        out = g_texture.data ? &g_texture : nullptr;
    } else if (equalsNoCase(path, ringmodel::FILL_TEXTURE_PATH)) {
        if (!g_fill_texture.data) {
            if (EmbeddedFile *f = keep(ringmodel::FILL_TEXTURE_PATH, ringmodel::fillTexture())) g_fill_texture = *f;
        }
        out = g_fill_texture.data ? &g_fill_texture : nullptr;
    } else if (keptPath(path)) {
        // Ground shapes (0.9.31): only the files still kept; a freed one is not served.
        for (const Draped &d : g_draped)
            if (equalsNoCase(path, d.path.c_str())) {
                out = d.file;
                break;
            }
    } else if (equalsNoCase(path, TIP_PATH)) { // 1.2
        out = g_tip_file;
    } else if (startsWithNoCase(path, GREY_PREFIX)) { // 1.2
        for (const GreyIcon &g : g_grey)
            if (equalsNoCase(path, g.path.c_str())) out = g.file;
    } else {
        for (int i = 0; i < g_generated_count && !out; i++)
            if (equalsNoCase(path, g_generated[i]->path)) out = g_generated[i];
        float radius = 0;
        unsigned int rgba = 0;
        int used = 0;
        const char *rest = path + strlen("Spells\\DPRing");
        if (!out && g_generated_count < MAX_GENERATED && sscanf(rest, "_%f_%8x%n", &radius, &rgba, &used) == 2 &&
            equalsNoCase(rest + used, ".m2") && radius >= MIN_RING && radius <= MAX_RING) {
            ringmodel::Rgba c = {(float)(rgba >> 24) / 255.0f, (float)((rgba >> 16) & 0xFF) / 255.0f,
                                 (float)((rgba >> 8) & 0xFF) / 255.0f, (float)(rgba & 0xFF) / 255.0f};
            if (EmbeddedFile *f = keep(path, ringmodel::ringModel(radius, c))) out = g_generated[g_generated_count++] = f;
        }
        float back = 0;
        if (!out && g_generated_count < MAX_GENERATED &&
            sscanf(rest, "D_%f_%f_%8x%n", &radius, &back, &rgba, &used) == 3 && equalsNoCase(rest + used, ".m2") &&
            radius >= MIN_RING && radius <= MAX_RING && back >= 0 && back <= radius) {
            ringmodel::Rgba c = {(float)(rgba >> 24) / 255.0f, (float)((rgba >> 16) & 0xFF) / 255.0f,
                                 (float)((rgba >> 8) & 0xFF) / 255.0f, (float)(rgba & 0xFF) / 255.0f};
            if (EmbeddedFile *f = keep(path, ringmodel::dRingModel(radius, back, c)))
                out = g_generated[g_generated_count++] = f;
        }
        ringmodel::ShapeSpec spec;
        if (!out && g_generated_count < MAX_GENERATED && parseShapePath(rest, &spec)) {
            if (EmbeddedFile *f = keep(path, ringmodel::filledModel(spec))) out = g_generated[g_generated_count++] = f;
        }
    }
    LeaveCriticalSection(&g_files_lock);
    return out;
}

void onWorldUpdate() {
    if (g_module_active[MOD_MODELS]) tick();
}

void onWorldCleanup() {
    if (g_module_active[MOD_MODELS]) destroyEntities(); // definitions stay, respawned on the next update
    areacb::onWorldCleanup();
}

void setAddonCap(int pct) { g_pool.capPct = pct; }
int addonCap() { return g_pool.capPct; }

bool install(bool world_hooks_shared) {
    InitializeCriticalSection(&g_files_lock);
    g_pool.capacity = MAX_MODELS;
    bool ok = hook(FN_RENDER_SELECTION_CIRCLE, &renderCircleDetour, &o_renderCircle, "RenderSelectionCircle");
    if (world_hooks_shared) return ok; // worldmarkers' detours call onWorldUpdate / onWorldCleanup
    ok &= hook(FN_ON_WORLD_UPDATE, &worldUpdateDetour, &o_worldUpdate, "OnWorldUpdate (models)");
    ok &= hook(FN_CLEANUP_WORLD_AND_ENTITIES, &worldCleanupDetour, &o_worldCleanup, "CleanupWorldAndEntities (models)");
    return ok;
}

void registerLua() {
    // 0.9.58: the last session's pool use, for raid logs.
    if (g_pool.peak || g_pool.refusals[modelpool::R_POOL_FULL] || g_pool.refusals[modelpool::R_ADDON_CAP]) {
        char who[256] = "";
        size_t k = 0;
        for (int i = 0; i < g_pool.n && k < sizeof who - 64; i++)
            if (g_pool.a[i].spawned)
                k += (size_t)snprintf(who + k, sizeof who - k, "%s%s %u (%u refused)", k ? ", " : "", g_pool.a[i].name,
                                      g_pool.a[i].spawned, g_pool.a[i].refused);
        LOG("models: so far: peak %d of %d models alive (addon cap %d), max update %.2f ms; refused: %u pool full, "
            "%u addon cap, %u ground shapes full; spawned by %s",
            g_pool.peak, g_pool.capacity, g_pool.addonCap(), g_ustats.max_ms, g_pool.refusals[modelpool::R_POOL_FULL],
            g_pool.refusals[modelpool::R_ADDON_CAP], g_pool.refusals[modelpool::R_GROUND_FULL], k ? who : "no addon");
    }
    removeAll();
    if (g_circle_facing) makeTip(); // behind the loading screen
    lua::registerFunction("DP_SpawnModel", &luaSpawnModel);
    lua::registerFunction("DP_SetModelPosition", &luaSetModelPosition);
    lua::registerFunction("DP_AttachModel", &luaAttachModel);
    lua::registerFunction("DP_RemoveModel", &luaRemoveModel);
    lua::registerFunction("DP_RemoveAllModels", &luaRemoveAllModels);
    lua::registerFunction("DP_ModelExists", &luaModelExists);
    lua::registerFunction("DP_RingModelPath", &luaRingModelPath);
    lua::registerFunction("DP_DRingModelPath", &luaDRingModelPath);
    lua::registerFunction("DP_GetNearbyCreatures", &luaGetNearbyCreatures);
    lua::registerFunction("DP_ScanCreatures", &luaScanCreatures);
    lua::registerFunction("DP_GetRaidTargets", &luaGetRaidTargets); // 1.3
    lua::registerFunction("DP_UnitWorldPosition", &luaUnitWorldPosition);
    lua::registerFunction("DP_UnitLevel", &luaUnitLevel);
    lua::registerFunction("DP_UnitTarget", &luaUnitTarget);
    lua::registerFunction("DP_GetModelStats", &luaGetModelStats);
    lua::registerFunction("DP_ShapeModelPath", &luaShapeModelPath);
    lua::registerFunction("DP_SpawnGroundShape", &luaSpawnGroundShape);
    lua::registerFunction("DP_AttachGroundShape", &luaAttachGroundShape);
    lua::registerFunction("DP_UpdateGroundShape", &luaUpdateGroundShape);
    lua::registerFunction("DP_SpawnIcon", &luaSpawnIcon);   // 1.2
    lua::registerFunction("DP_AttachIcon", &luaAttachIcon); // 1.2
    lua::registerFunction("DP_UpdateIcon", &luaUpdateIcon); // 1.2
    lua::registerFunction("DP_GroundHeight", &luaGroundHeight);
    lua::registerFunction("DP_LineOfSight", &luaLineOfSight);         // 1.1
    lua::registerFunction("DP_UnitLineOfSight", &luaUnitLineOfSight); // 1.1
    lua::registerFunction("DP_GetAreaEffects", &luaGetAreaEffects);
    lua::registerFunction("DP_ScanAreaEffects", &luaScanAreaEffects);
    lua::registerFunction("DP_GetGameObjects", &luaGetGameObjects);
    lua::registerFunction("DP_ScanGameObjects", &luaScanGameObjects);
}

void remove() { destroyEntities(); }

} // namespace models
