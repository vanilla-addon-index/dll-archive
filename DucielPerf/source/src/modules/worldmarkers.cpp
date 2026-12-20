// World Markers: up to 5 animated markers placed in the world.
// Port of WeirdUtils src/worldmarkers/worldmarkers.zig.
//
// Lua API (globals):
//   WorldMarker(index [, x, y, z | "unit"])  place at coords / unit / cursor
//   ClearWorldMarker([index])                clear one or all
//   GetWorldMarker(index) -> x, y, z, mapId
//   CanSetWorldMarker()   -> 1 if leader/assist
//   0.9.61 (setting solo_markers, default on): outside a group, world markers can be
//   placed (they used to need leader or assist), and SetRaidTarget sets raid target
//   icons for you alone (the server ignores the request without a group): the client's
//   own table (0xB71368, 8 GUIDs) is updated as its MSG_RAID_TARGET_UPDATE handler
//   (0x4BA220) does it, heads refreshed (0x608A90), RAID_TARGET_UPDATE fired.
//   Joining a group replaces them with the group's icons.
//   0.9.62 (setting raid_icons_walls, default off): raid target icons over heads are
//   2D UI (the unit's overhead name frame, unit+0xE60), drawn over everything. While a
//   marked unit is out of sight (camera -> unit ray blocked by terrain or buildings),
//   its icon is hidden (0x7CBE20 with index 8, as the client clears it) and shown again
//   (0x608A90) when it is back in sight. On: drawn through walls as the game does.
//   SetWorldMarkersOnTop([on]) -> 1 | nil   0.9.59: draw the markers through walls,
//                            terrain and units (query without an argument). Not saved:
//                            off again at each login and /reload.
// Lua API (WorldMarkers table, used by the embedded addon's sync protocol):
//   WorldMarkers.SetMarkerSync(i, x, y, z, map, sender)
//   WorldMarkers.ClearMarkerSync([i,] sender)
#include <string.h>

#include <stdlib.h>

#include "../core/core.h"
#include "../core/embedded.h"
#include "../core/files.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "m2patch_core.h"
#include "prologue_core.h"
#include "modules.h"

namespace worldmarkers {

volatile bool g_solo_markers = true; // 0.9.61, setting solo_markers
volatile bool g_icons_through_walls = false; // 0.9.62, setting raid_icons_walls

// --- Addresses -------------------------------------------------------------------
namespace {
constexpr uintptr_t FN_CREATE_ENTITY_INSTANCE = 0x006707c0; // __fastcall(path, pos*, [facing, flags, updateNow, 0, 0])
constexpr uintptr_t FN_CLEANUP_WORLD_AND_ENTITIES = 0x0066fc40; // __stdcall()
constexpr uintptr_t FN_CLEANUP_ENTITY = 0x00670d50;         // __fastcall(entity)
constexpr uintptr_t PTR_WORLD_FRAME = 0x00B4B2BC;
constexpr uintptr_t FN_UPDATE_HIT_TEST = 0x00481F00;        // __fastcall(worldFrame)
constexpr uintptr_t FN_WORLD_INTERSECTION_TEST = 0x00480DF0; // __thiscall(wf, start*, end*, flags, result*)
constexpr uintptr_t WF_HIT_TYPE = 0x350;
constexpr uintptr_t WF_HIT_TERRAIN_X = 0x360;
constexpr uintptr_t WF_HIT_TERRAIN_Y = 0x364;
constexpr uintptr_t WF_HIT_TERRAIN_Z = 0x368;
constexpr uintptr_t WF_RAY_START = 0x370;
constexpr uintptr_t WF_RAY_END = 0x37C;
constexpr uintptr_t FN_ON_WORLD_UPDATE = 0x00482EA0;         // __fastcall(frame)
constexpr uintptr_t FN_PLAY_BONE_ANIMATION = 0x007121a0;     // __thiscall(model, 7 args)
constexpr uintptr_t FN_SET_UNIT_POSITION = 0x00698e20;       // __fastcall(entity, pos*, [facing])

constexpr int NUM_MARKERS = 5;
constexpr float MARKER_Z_OFFSET = 2.0f;

// Raid_UI_FX model animations
constexpr uint32_t ANIM_HOLD = 158;  // sustained idle (loops)
constexpr uint32_t ANIM_DECAY = 159; // 666 ms shrink-out
constexpr uint32_t DECAY_DURATION_MS = 650;
// Delay before queuing Hold after the Stand grow-in starts; shorter makes the
// engine blend-accelerate Stand (empirical, from WeirdUtils).
constexpr uint32_t HOLD_QUEUE_DELAY_MS = 2000;

constexpr float RESPAWN_DISTANCE_SQ = 200.0f * 200.0f;
constexpr uint32_t RESPAWN_CHECK_INTERVAL_MS = 1000;
constexpr uint32_t ZOMBIE_CHECK_INTERVAL_MS = 3000;
constexpr int MAX_DESPAWNING = 8;

const char *const MODEL_PATHS[NUM_MARKERS] = {
    "Spells\\Raid_UI_FX_Cyan.m2",   // 1 - blue square
    "Spells\\Raid_UI_FX_Green.m2",  // 2 - green triangle
    "Spells\\Raid_UI_FX_Purple.m2", // 3 - purple diamond
    "Spells\\Raid_UI_FX_Red.m2",    // 4 - red cross
    "Spells\\Raid_UI_FX_Yellow.m2", // 5 - yellow star
};

// 0.9.59: the same models with "no depth test" in every material (m2patch_core.h),
// under their own paths (the game caches models by path). The ground circle and the
// icon are materials; the few sparks are particles and stay behind walls.
const char *const TOP_PATHS[NUM_MARKERS] = {
    "Spells\\Raid_UI_FX_Cyan_DPTop.m2",
    "Spells\\Raid_UI_FX_Green_DPTop.m2",
    "Spells\\Raid_UI_FX_Purple_DPTop.m2",
    "Spells\\Raid_UI_FX_Red_DPTop.m2",
    "Spells\\Raid_UI_FX_Yellow_DPTop.m2",
};
EmbeddedFile g_top_files[NUM_MARKERS]; // built at install, kept for the process
bool g_on_top;

const char *modelPath(int i) { return g_on_top && g_top_files[i].data ? TOP_PATHS[i] : MODEL_PATHS[i]; }

// --- State -------------------------------------------------------------------------
// Definitions persist across zone changes; entities are transient.
struct MarkerDef {
    Vec3 pos;
    uint32_t map_id;
    bool active;
};

MarkerDef g_defs[NUM_MARKERS];
void *g_entities[NUM_MARKERS];
uint32_t g_created_tick[NUM_MARKERS];
bool g_hold_queued[NUM_MARKERS];

struct Despawning {
    void *entity;
    uint32_t start;
};
Despawning g_despawning[MAX_DESPAWNING];

uint32_t g_last_respawn_tick, g_last_zombie_tick;
bool g_was_in_group;

// --- Permissions ---------------------------------------------------------------------

// Party leader, raid leader or raid assist.
bool inGroup() { return wow::readGUID(addr::LEADER_GUID) != 0; }

bool canSetMarkers() {
    uint64_t me = wow::getPlayerGUID();
    if (me == 0) return false;
    if (g_solo_markers && !inGroup() && rd<uint32_t>(addr::RAID_ROSTER_COUNT) == 0) return true; // 0.9.61
    uint32_t raid_count = rd<uint32_t>(addr::RAID_ROSTER_COUNT);
    if (raid_count > 0) {
        uint32_t n = raid_count < 40 ? raid_count : 40;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t e = rd<uint32_t>(addr::RAID_ROSTER_ARRAY + i * 4);
            if (e < 0x10000) continue;
            if (wow::readGUID(e) == me) return rd<int32_t>(e + addr::ROSTER_ENTRY_RANK) > 0;
        }
        return false;
    }
    uint64_t leader = wow::readGUID(addr::LEADER_GUID);
    return leader != 0 && leader == me;
}

// Sender name comes from CHAT_MSG_ADDON (server-verified).
bool senderHasPermission(const char *sender) {
    if (!sender || !sender[0]) return false;
    uint32_t raid_count = rd<uint32_t>(addr::RAID_ROSTER_COUNT);
    if (raid_count > 0) {
        uint32_t n = raid_count < 40 ? raid_count : 40;
        for (uint32_t i = 0; i < n; i++) {
            uint32_t e = rd<uint32_t>(addr::RAID_ROSTER_ARRAY + i * 4);
            if (e < 0x10000) continue;
            if (rd<int32_t>(e + addr::ROSTER_ENTRY_RANK) <= 0) continue;
            if (strcmp(wow::getNameByGUID(wow::readGUID(e)), sender) == 0) return true;
        }
        return false;
    }
    uint64_t leader = wow::readGUID(addr::LEADER_GUID);
    if (leader == 0) return false;
    return strcmp(wow::getNameByGUID(leader), sender) == 0;
}

// --- Positions -------------------------------------------------------------------------

bool resolveUnitPosition(const char *unit, Vec3 *out) {
    uint64_t guid = wow::unitGUID(unit);
    if (guid == 0) return false;
    uint32_t obj = wow::getObjectByGUID(guid);
    if (obj == 0) return false;
    Vec3 p = wow::getUnitPosition(obj);
    if (p.x == 0 && p.y == 0 && p.z == 0) return false;
    *out = p;
    return true;
}

// World position under the mouse cursor. For object hits, re-raycast with
// terrain/WMO-only flags to get the ground behind the object.
bool getCursorTerrainPosition(Vec3 *out) {
    uint32_t wf = rd<uint32_t>(PTR_WORLD_FRAME);
    if (wf < 0x10000) return false;
    wr<uint32_t>(wf + WF_HIT_TERRAIN_X, 0);
    wr<uint32_t>(wf + WF_HIT_TERRAIN_Y, 0);
    wr<uint32_t>(wf + WF_HIT_TERRAIN_Z, 0);
    fn<void(__fastcall *)(uint32_t)>(FN_UPDATE_HIT_TEST)(wf);

    Vec3 p;
    if (rd<uint32_t>(wf + WF_HIT_TYPE) == 2) {
        uint8_t result[0x34];
        memset(result, 0, sizeof result);
        fn<uint32_t(__fastcall *)(uint32_t, int, uint32_t, uint32_t, uint32_t, uint32_t)>(FN_WORLD_INTERSECTION_TEST)(
            wf, 0, wf + WF_RAY_START, wf + WF_RAY_END, 0, (uint32_t)(uintptr_t)result);
        memcpy(&p, result + 0x08, sizeof p);
    } else {
        p.x = rd<float>(wf + WF_HIT_TERRAIN_X);
        p.y = rd<float>(wf + WF_HIT_TERRAIN_Y);
        p.z = rd<float>(wf + WF_HIT_TERRAIN_Z);
    }
    if (p.x == 0 && p.y == 0 && p.z == 0) return false;
    *out = p;
    return true;
}

// --- Entities and animation ----------------------------------------------------------

void *createEntity(const char *path, float *pos) {
    uint32_t r = fn<uint32_t(__fastcall *)(const char *, float *, float, uint32_t, uint32_t, uint32_t, uint32_t)>(
        FN_CREATE_ENTITY_INSTANCE)(path, pos, 0.0f, 0, 1, 0, 0);
    return r ? (void *)(uintptr_t)r : nullptr;
}

void cleanupEntity(void *e) { fn<void(__fastcall *)(void *)>(FN_CLEANUP_ENTITY)(e); }

void setPosition(void *e, float *pos) {
    fn<void(__fastcall *)(void *, float *, float)>(FN_SET_UNIT_POSITION)(e, pos, 0.0f);
}

void playAnimation(void *entity, uint32_t anim, bool queue) {
    uint32_t model = rd<uint32_t>((uintptr_t)entity + 0x88);
    if (model < 0x10000) return;
    const float speed = 1.0f;
    uint32_t speed_bits;
    memcpy(&speed_bits, &speed, 4);
    fn<void(__fastcall *)(uint32_t, int, uint32_t, uint32_t, int32_t, uint32_t, uint32_t, uint32_t, uint32_t)>(
        FN_PLAY_BONE_ANIMATION)(model, 0, 0xFFFFFFFF, anim, -1, 0, speed_bits, 1, queue ? 1 : 0);
}

void cleanupDespawning() {
    uint32_t now = GetTickCount();
    for (Despawning &d : g_despawning) {
        if (d.entity && now - d.start >= DECAY_DURATION_MS) {
            cleanupEntity(d.entity);
            d.entity = nullptr;
        }
    }
}

void beginDespawn(void *entity) {
    playAnimation(entity, ANIM_DECAY, true);
    for (Despawning &d : g_despawning) {
        if (!d.entity) {
            d.entity = entity;
            d.start = GetTickCount();
            return;
        }
    }
    cleanupEntity(g_despawning[0].entity); // all slots full: reuse the first
    g_despawning[0].entity = entity;
    g_despawning[0].start = GetTickCount();
}

bool spawnEntity(int i, Vec3 p) {
    float pos[3] = {p.x, p.y, p.z + MARKER_Z_OFFSET};
    void *e = createEntity(modelPath(i), pos);
    if (!e) {
        LOG("worldmarkers: failed to create marker %d", i + 1);
        return false;
    }
    // Creation snaps the position to the terrain grid; re-apply the exact one.
    float exact[3] = {p.x, p.y, p.z + MARKER_Z_OFFSET};
    setPosition(e, exact);
    g_entities[i] = e;
    g_created_tick[i] = GetTickCount();
    g_hold_queued[i] = false;
    return true;
}

void clearEntity(int i) {
    cleanupDespawning();
    if (g_entities[i]) {
        beginDespawn(g_entities[i]);
        g_entities[i] = nullptr;
        g_hold_queued[i] = false;
    }
}

bool placeMarker(int i, Vec3 p) {
    clearEntity(i);
    g_defs[i].pos = p;
    g_defs[i].map_id = wow::getMapId();
    g_defs[i].active = true;
    return spawnEntity(i, p);
}

void clearMarker(int i) {
    clearEntity(i);
    memset(&g_defs[i], 0, sizeof g_defs[i]);
}

void clearAllMarkers() {
    cleanupDespawning();
    for (int i = 0; i < NUM_MARKERS; i++) {
        if (g_entities[i]) {
            beginDespawn(g_entities[i]);
            g_entities[i] = nullptr;
        }
        memset(&g_defs[i], 0, sizeof g_defs[i]);
    }
}

// Destroy all live entities (definitions are kept for respawn). Idempotent.
void destroyAllEntities() {
    for (int i = 0; i < NUM_MARKERS; i++) {
        if (g_entities[i]) {
            cleanupEntity(g_entities[i]);
            g_entities[i] = nullptr;
        }
        g_hold_queued[i] = false;
        g_created_tick[i] = 0;
    }
    for (Despawning &d : g_despawning) {
        if (d.entity) {
            cleanupEntity(d.entity);
            d.entity = nullptr;
        }
    }
}

// --- Per-frame tick ----------------------------------------------------------------------

void raidIconsTick(uint32_t now); // 0.9.62, below

void tick() {
    uint32_t now = GetTickCount();

    // Leader GUID is set in both party and raid; clear markers when going solo.
    bool in_group = wow::readGUID(addr::LEADER_GUID) != 0;
    if (g_was_in_group && !in_group) clearAllMarkers();
    g_was_in_group = in_group;

    cleanupDespawning();
    raidIconsTick(now); // 0.9.62

    for (int i = 0; i < NUM_MARKERS; i++) {
        if (g_hold_queued[i] || !g_entities[i]) continue;
        if (now - g_created_tick[i] < HOLD_QUEUE_DELAY_MS) continue;
        playAnimation(g_entities[i], ANIM_HOLD, true);
        g_hold_queued[i] = true;
    }

    // Entities culled by the game drop to refcount 1: destroy and respawn later.
    if (now - g_last_zombie_tick >= ZOMBIE_CHECK_INTERVAL_MS) {
        g_last_zombie_tick = now;
        for (int i = 0; i < NUM_MARKERS; i++) {
            if (!g_entities[i]) continue;
            if (rd<uint16_t>((uintptr_t)g_entities[i] + 0x0E) <= 1) {
                cleanupEntity(g_entities[i]);
                g_entities[i] = nullptr;
                g_hold_queued[i] = false;
            }
        }
    }

    // Respawn markers within 200 yards from their definitions.
    if (now - g_last_respawn_tick >= RESPAWN_CHECK_INTERVAL_MS) {
        g_last_respawn_tick = now;
        uint32_t player = wow::getLocalPlayer();
        if (player) {
            Vec3 pp = wow::getUnitPosition(player);
            if (pp.x != 0 || pp.y != 0 || pp.z != 0) {
                uint32_t map = wow::getMapId();
                for (int i = 0; i < NUM_MARKERS; i++) {
                    if (!g_defs[i].active || g_entities[i] || g_defs[i].map_id != map) continue;
                    float dx = pp.x - g_defs[i].pos.x, dy = pp.y - g_defs[i].pos.y, dz = pp.z - g_defs[i].pos.z;
                    if (dx * dx + dy * dy + dz * dz < RESPAWN_DISTANCE_SQ) spawnEntity(i, g_defs[i].pos);
                }
            }
        }
    }
}

// --- Lua API ------------------------------------------------------------------------------

int pushMarkerDef(lua_State L, int i) {
    if (!g_defs[i].active) return 0;
    lua::pushnumber(L, g_defs[i].pos.x);
    lua::pushnumber(L, g_defs[i].pos.y);
    lua::pushnumber(L, g_defs[i].pos.z);
    lua::pushnumber(L, (double)g_defs[i].map_id);
    return 4;
}

// Returns a 0-based index from Lua argument `arg`, or -1.
int markerIndex(lua_State L, int arg) {
    if (!lua::isnumber(L, arg)) return -1;
    int i = (int)lua::tonumber(L, arg);
    return (i >= 1 && i <= NUM_MARKERS) ? i - 1 : -1;
}

// WorldMarker(index [, x, y, z | "unit"]) -> x, y, z, mapId | nil (no permission)
// | -1 (failure) | -2 (battleground)
int __fastcall luaWorldMarker(lua_State L) {
    if (wow::isInBattleground()) {
        lua::pushnumber(L, -2.0);
        return 1;
    }
    if (!canSetMarkers()) return 0;
    int nargs = lua::gettop(L);
    int i = nargs >= 1 ? markerIndex(L, 1) : -1;
    if (i < 0) {
        lua::pushnumber(L, -1.0);
        return 1;
    }
    Vec3 p;
    bool ok;
    if (nargs >= 4 && lua::isnumber(L, 2)) {
        p.x = (float)lua::tonumber(L, 2);
        p.y = (float)lua::tonumber(L, 3);
        p.z = (float)lua::tonumber(L, 4);
        ok = true;
    } else if (nargs >= 2 && lua::isstring(L, 2)) {
        const char *unit = lua::tostring(L, 2);
        ok = unit && resolveUnitPosition(unit, &p);
    } else {
        ok = getCursorTerrainPosition(&p);
    }
    if (!ok || !placeMarker(i, p)) {
        lua::pushnumber(L, -1.0);
        return 1;
    }
    return pushMarkerDef(L, i);
}

// ClearWorldMarker([index]) -> 1 | nil
int __fastcall luaClearWorldMarker(lua_State L) {
    if (!canSetMarkers()) return 0;
    int nargs = lua::gettop(L);
    if (nargs == 0 || lua::type(L, 1) == lua::TNIL) {
        clearAllMarkers();
        lua::pushnumber(L, 1.0);
        return 1;
    }
    int i = markerIndex(L, 1);
    if (i < 0) return 0;
    clearMarker(i);
    lua::pushnumber(L, 1.0);
    return 1;
}

// GetWorldMarker(index) -> x, y, z, mapId | nil
int __fastcall luaGetWorldMarker(lua_State L) {
    if (lua::gettop(L) < 1) return 0;
    int i = markerIndex(L, 1);
    return i < 0 ? 0 : pushMarkerDef(L, i);
}

// CanSetWorldMarker() -> 1 | nil
int __fastcall luaCanSetMarkers(lua_State L) {
    if (wow::isInBattleground() || !canSetMarkers()) return 0;
    lua::pushnumber(L, 1.0);
    return 1;
}

// WorldMarkers.SetMarkerSync(i, x, y, z, mapId, sender): store a remote
// marker; proximity respawn creates the entity.
int __fastcall luaSetMarkerSync(lua_State L) {
    if (wow::isInBattleground() || lua::gettop(L) < 6) return 0;
    for (int a = 1; a <= 5; a++)
        if (!lua::isnumber(L, a)) return 0;
    if (!lua::isstring(L, 6)) return 0;
    if (!senderHasPermission(lua::tostring(L, 6))) return 0;
    int i = markerIndex(L, 1);
    if (i < 0) return 0;
    clearEntity(i);
    g_defs[i].pos.x = (float)lua::tonumber(L, 2);
    g_defs[i].pos.y = (float)lua::tonumber(L, 3);
    g_defs[i].pos.z = (float)lua::tonumber(L, 4);
    g_defs[i].map_id = (uint32_t)lua::tonumber(L, 5);
    g_defs[i].active = true;
    return 0;
}

// WorldMarkers.ClearMarkerSync(sender) / ClearMarkerSync(i, sender)
int __fastcall luaClearMarkerSync(lua_State L) {
    int nargs = lua::gettop(L);
    if (nargs < 1) return 0;
    if (lua::isstring(L, 1) && (nargs == 1 || !lua::isnumber(L, 1))) {
        if (senderHasPermission(lua::tostring(L, 1))) clearAllMarkers();
        return 0;
    }
    if (nargs >= 2 && lua::isnumber(L, 1) && lua::isstring(L, 2)) {
        if (!senderHasPermission(lua::tostring(L, 2))) return 0;
        int i = markerIndex(L, 1);
        if (i >= 0) clearMarker(i);
    }
    return 0;
}

// Markers drawn on top or not: the live ones are made again from the other model.
void setOnTop(bool on) {
    if (on == g_on_top) return;
    g_on_top = on;
    LOG("worldmarkers: %s", on ? "drawn on top (through walls)" : "drawn normally");
    uint32_t map = wow::getMapId();
    for (int i = 0; i < NUM_MARKERS; i++) {
        if (!g_entities[i]) continue;
        cleanupEntity(g_entities[i]);
        g_entities[i] = nullptr;
        g_hold_queued[i] = false;
        if (g_defs[i].active && g_defs[i].map_id == map) spawnEntity(i, g_defs[i].pos);
    }
}

// SetWorldMarkersOnTop([on]) -> 1 | nil
int __fastcall luaSetOnTop(lua_State L) {
    if (lua::gettop(L) >= 1) setOnTop(lua::isnumber(L, 1) ? lua::tonumber(L, 1) != 0 : lua::toboolean(L, 1));
    if (!g_on_top) return 0;
    lua::pushnumber(L, 1);
    return 1;
}

// 0.9.59: the markers' models with no depth test; all five or none.
bool buildTopFiles() {
    for (int i = 0; i < NUM_MARKERS; i++) {
        const EmbeddedFile *src = nullptr; // any module: this one is not marked active yet
        for (size_t k = 0; k < g_embedded_file_count && !src; k++)
            if (filePathEquals(g_embedded_files[k].path, MODEL_PATHS[i])) src = &g_embedded_files[k];
        size_t n = src ? src->size() : 0;
        unsigned char *copy = n ? (unsigned char *)malloc(n) : nullptr;
        if (copy) memcpy(copy, src->data, n);
        if (!copy || m2patch::orMaterialFlags(copy, n, m2patch::NO_DEPTH_TEST) == 0) {
            free(copy);
            LOG("worldmarkers: no on-top model for marker %d; SetWorldMarkersOnTop not available", i + 1);
            for (int j = 0; j < i; j++) free((void *)g_top_files[j].data), g_top_files[j] = EmbeddedFile{};
            return false;
        }
        g_top_files[i] = EmbeddedFile{TOP_PATHS[i], copy, copy + n, -1};
    }
    return true;
}

// --- Raid target icons outside a group (0.9.61) -----------------------------------------

constexpr uintptr_t FN_SET_RAID_TARGET = 0x4BBEC0; // Lua SetRaidTarget(unit, index), __fastcall(L)
constexpr uintptr_t RAID_TARGETS = 0xB71368;       // 8 GUIDs: icon 1..8
constexpr uintptr_t FN_UNIT_REFRESH_RAID_ICON = 0x608A90; // __thiscall(unit)
constexpr uintptr_t FN_SIGNAL_EVENT = 0x703E50;           // __fastcall(event id)
constexpr int EVENT_RAID_TARGET_UPDATE = 0x219;
const uint8_t k_set_raid_target[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x24, 0x53, 0x56, 0x57};

typedef int(__fastcall *LuaFn)(lua_State L);
LuaFn o_setRaidTarget;

uint64_t &raidTarget(int i) { return *(uint64_t *)(RAID_TARGETS + 8 * (uintptr_t)i); }

void refreshIcon(uint64_t guid) {
    if (!guid) return;
    uint32_t obj = wow::getObjectByGUID(guid);
    if (!obj) return;
    uint32_t type = rd<uint32_t>(obj + addr::OBJECT_TYPE_OFFSET);
    if (type == 3 || type == 4) fn<void(__fastcall *)(uint32_t)>(FN_UNIT_REFRESH_RAID_ICON)(obj);
}

// Icon `index` (1..8) on `guid`, or 0: none. One icon per unit, one unit per icon,
// as the server keeps them.
void setRaidTargetLocal(uint64_t guid, int index) {
    for (int i = 0; i < 8; i++)
        if (raidTarget(i) == guid && i != index - 1) raidTarget(i) = 0, refreshIcon(guid);
    if (index >= 1 && index <= 8) {
        uint64_t old = raidTarget(index - 1);
        raidTarget(index - 1) = guid;
        if (old != guid) refreshIcon(old);
        refreshIcon(guid);
    }
    fn<void(__fastcall *)(int)>(FN_SIGNAL_EVENT)(EVENT_RAID_TARGET_UPDATE);
}

// --- Raid target icons hidden behind walls (0.9.62) ---------------------------------------

constexpr uintptr_t UNIT_NAME_FRAME = 0xE60;      // the overhead name frame (name, raid icon)
constexpr uintptr_t FN_NAME_FRAME_SET_ICON = 0x7CBE20; // __thiscall(frame, index 0..7; 8+ = none), ret 4
constexpr uintptr_t FN_WORLD_INTERSECT = 0x00672170;   // __fastcall(start*, end*, 0, hit*, fraction*, flags)
constexpr uint32_t SIGHT_FLAGS = 0x100111;              // terrain, buildings, doodads: as the client's LOS checks
constexpr uintptr_t CAMERA = 0x65B8, CAMERA_POS = 0x08; // [[0xB4B2BC]+0x65B8]+8, as 0x481900 reads it
constexpr uint32_t ICON_CHECK_MS = 50, ICON_REHIDE_MS = 500;
const uint8_t k_set_icon[] = {0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x10, 0x8B, 0x45, 0x08, 0x83, 0xF8, 0x08};

struct IconState {
    uint64_t guid;
    bool hidden;
    uint32_t hidden_at;
};
IconState g_icons[8];
uint32_t g_icons_checked;
bool g_icons_ok; // the client's code is as expected (install)

bool cameraPosition(float *out) {
    uint32_t wf = rd<uint32_t>(PTR_WORLD_FRAME);
    if (!wow::isValidPtr(wf)) return false;
    uint32_t cam = rd<uint32_t>(wf + CAMERA);
    if (!wow::isValidPtr(cam)) return false;
    for (int i = 0; i < 3; i++) out[i] = rd<float>(cam + CAMERA_POS + 4 * i);
    return true;
}

bool inSight(const float *from, float x, float y, float z) {
    float s[3] = {from[0], from[1], from[2]}, e[3] = {x, y, z}, hit[3] = {0, 0, 0}, frac = 1.0f;
    uint32_t r = fn<uint32_t(__fastcall *)(float *, float *, int, float *, float *, uint32_t)>(FN_WORLD_INTERSECT)(
        s, e, 0, hit, &frac, SIGHT_FLAGS);
    return (r & 0xFF) == 0;
}

void setIcon(uint32_t frame, int index) {
    fn<void(__fastcall *)(uint32_t, uint32_t, int)>(FN_NAME_FRAME_SET_ICON)(frame, 0, index);
}

// Every 50 ms: each marked unit's icon hidden while it is out of sight.
void raidIconsTick(uint32_t now) {
    if (!g_icons_ok || now - g_icons_checked < ICON_CHECK_MS) return;
    g_icons_checked = now;
    float cam[3];
    bool have_cam = cameraPosition(cam);
    for (int i = 0; i < 8; i++) {
        IconState &st = g_icons[i];
        uint64_t guid = raidTarget(i);
        if (guid != st.guid) st.guid = guid, st.hidden = false; // the game set this icon again
        if (!guid) continue;
        uint32_t obj = wow::getObjectByGUID(guid);
        if (!obj) {
            st.hidden = false;
            continue;
        }
        uint32_t type = rd<uint32_t>(obj + addr::OBJECT_TYPE_OFFSET);
        uint32_t frame = (type == 3 || type == 4) ? rd<uint32_t>(obj + UNIT_NAME_FRAME) : 0;
        if (!wow::isValidPtr(frame)) {
            st.hidden = false;
            continue;
        }
        bool visible = g_icons_through_walls || !have_cam;
        if (!visible) {
            Vec3 p = wow::getUnitPosition(obj);
            uint32_t d = wow::getDescriptor(obj);
            float bounding = wow::isValidPtr(d) ? rd<float>(d + addr::DESC_UNIT_BOUNDING_RADIUS) : 0.0f;
            float head = 4.0f * bounding > 2.5f ? 4.0f * bounding : 2.5f;
            visible = inSight(cam, p.x, p.y, p.z + 1.0f) || inSight(cam, p.x, p.y, p.z + head);
        }
        if (visible && st.hidden) {
            fn<void(__fastcall *)(uint32_t)>(FN_UNIT_REFRESH_RAID_ICON)(obj); // shown again by the game's code
            st.hidden = false;
        } else if (!visible && (!st.hidden || now - st.hidden_at >= ICON_REHIDE_MS)) {
            setIcon(frame, 8); // also again every 0.5 s, should the game show it meanwhile
            st.hidden = true;
            st.hidden_at = now;
        }
    }
}

int __fastcall setRaidTargetDetour(lua_State L) {
    if (!g_solo_markers || inGroup() || rd<uint32_t>(addr::RAID_ROSTER_COUNT) != 0 || !lua::isstring(L, 1) ||
        !lua::isnumber(L, 2))
        return o_setRaidTarget(L); // in a group, or wrong arguments: the game's own
    uint64_t guid = wow::unitGUID(lua::tostring(L, 1));
    if (!guid) return 0;
    double v = lua::tonumber(L, 2);
    setRaidTargetLocal(guid, v >= 1 && v <= 8 ? (int)v : 0);
    return 0;
}

// --- Hooks ----------------------------------------------------------------------------------

typedef void(__fastcall *WorldUpdateFn)(uint32_t);
WorldUpdateFn o_worldUpdate;
void __fastcall worldUpdateDetour(uint32_t frame) {
    tick();
    models::onWorldUpdate(); // shares this hook (see models::install)
    o_worldUpdate(frame);
}

// Destroy our entities before world teardown (map change, logout, exit).
typedef void(__stdcall *WorldCleanupFn)();
WorldCleanupFn o_worldCleanup;
void __stdcall worldCleanupDetour() {
    destroyAllEntities();
    models::onWorldCleanup();
    o_worldCleanup();
}

} // namespace

const EmbeddedFile *findTopFile(const char *path) {
    if (!path || !g_top_files[0].data) return nullptr;
    for (int i = 0; i < NUM_MARKERS; i++)
        if (filePathEquals(path, TOP_PATHS[i])) return &g_top_files[i];
    return nullptr;
}

bool install() {
    if (!module_mutex_acquire("worldmarkers")) return false;
    buildTopFiles();
    g_icons_ok = memcmp((const void *)FN_NAME_FRAME_SET_ICON, k_set_icon, sizeof k_set_icon) == 0;
    if (!g_icons_ok) LOG("worldmarkers: 0x7CBE20 has unexpected bytes: raid target icons stay visible through walls");
    // 1.2: nampower 5 detours SetRaidTarget too (its NP_EnableLocalSetRaidTarget, the same
    // icons outside a group): chained, whichever loads first. Solo, the outer one sets the
    // icon and returns; in a group both pass the call on to the game's.
    const prologue::State srt = prologue::checkClient(FN_SET_RAID_TARGET, k_set_raid_target, sizeof k_set_raid_target);
    if (srt != prologue::CHANGED) {
        if (srt == prologue::OTHER_DLL) {
            char d[MAX_PATH + 32];
            LOG("worldmarkers: SetRaidTarget 0x4BBEC0 already detoured by another DLL (jump to %s, nampower's "
                "NP_EnableLocalSetRaidTarget?): chained",
                prologue::describe(prologue::jmpTarget((const uint8_t *)FN_SET_RAID_TARGET, FN_SET_RAID_TARGET), d,
                                   sizeof d));
        }
        hook(FN_SET_RAID_TARGET, &setRaidTargetDetour, &o_setRaidTarget, "SetRaidTarget (solo)");
    } else
        LOG("worldmarkers: SetRaidTarget 0x4BBEC0 has unexpected bytes (another DLL?): no raid target icons outside a group");
    bool ok = hook(FN_ON_WORLD_UPDATE, &worldUpdateDetour, &o_worldUpdate, "OnWorldUpdate");
    ok &= hook(FN_CLEANUP_WORLD_AND_ENTITIES, &worldCleanupDetour, &o_worldCleanup, "CleanupWorldAndEntities");
    return ok;
}

void registerLua() {
    lua::registerFunction("WorldMarker", &luaWorldMarker);
    lua::registerFunction("ClearWorldMarker", &luaClearWorldMarker);
    lua::registerFunction("GetWorldMarker", &luaGetWorldMarker);
    lua::registerFunction("CanSetWorldMarker", &luaCanSetMarkers);
    setOnTop(false); // a new Lua state: the addon that turned it on is gone
    if (g_top_files[0].data) lua::registerFunction("SetWorldMarkersOnTop", &luaSetOnTop);
    static const lua::Reg lib[] = {
        {"SetMarkerSync", &luaSetMarkerSync},
        {"ClearMarkerSync", &luaClearMarkerSync},
        {nullptr, nullptr},
    };
    lua::openlib(lua::getContext(), "WorldMarkers", lib, 0);
}

void onLogout() { memset(g_defs, 0, sizeof g_defs); }

void remove() { destroyAllEntities(); }

} // namespace worldmarkers
