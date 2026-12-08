// Game memory access and WoW 1.12.1 (build 5875) helpers.
//
// Calling conventions: the client is MSVC-compiled and uses __fastcall,
// __thiscall, __stdcall and __cdecl. __thiscall is expressed portably as
// __fastcall with an unused EDX parameter: both pass the first argument in
// ECX and have the callee pop the stack arguments.
#pragma once

#include <stdint.h>
#include <windows.h>

// ---------------------------------------------------------------------------
// Raw memory access
// ---------------------------------------------------------------------------

template <typename T>
static inline T rd(uintptr_t addr) {
    return *(const volatile T *)addr;
}

template <typename T>
static inline void wr(uintptr_t addr, T value) {
    *(volatile T *)addr = value;
}

// Cast an address to a function pointer type.
template <typename F>
static inline F fn(uintptr_t addr) {
    return (F)addr;
}

// ---------------------------------------------------------------------------
// Shared addresses (from WeirdUtils src/offsets.zig)
// ---------------------------------------------------------------------------

namespace addr {
constexpr uintptr_t OBJECT_MANAGER_PTR = 0x00B41414;
constexpr uintptr_t OBJECT_LIST_OFFSET = 0xAC;
constexpr uintptr_t OBJECT_NEXT_OFFSET = 0xA4;
constexpr uintptr_t LOCAL_PLAYER_GUID_OFFSET = 0xC0;
constexpr uintptr_t OBJECT_TYPE_OFFSET = 0x14;
constexpr uintptr_t OBJECT_GUID_OFFSET = 0x30;
constexpr uintptr_t UNIT_DESCRIPTOR_OFFSET = 0x110;
constexpr uintptr_t OBJECT_DATA_OFFSET = 0x08;

constexpr uintptr_t DESC_ENTRY = 0x03 * 4;
constexpr uintptr_t DESC_NPC_FLAGS = 0x93 * 4;
constexpr uintptr_t DESC_UNIT_DYNAMIC_FLAGS = 0x8F * 4;
constexpr uint32_t UNIT_DYNFLAG_LOOTABLE = 0x0001;
constexpr uintptr_t DESC_GO_TYPE = 0x15 * 4;
// Indices from the client's update-field table (unit fields start at 6, after the object fields).
constexpr uintptr_t DESC_SCALE_X = 0x04 * 4;                 // OBJECT_FIELD_SCALE_X (float)
constexpr uintptr_t DESC_UNIT_BOUNDING_RADIUS = 0x81 * 4;    // UNIT_FIELD_BOUNDINGRADIUS (float, scaled)
constexpr uintptr_t DESC_UNIT_COMBAT_REACH = 0x82 * 4;       // UNIT_FIELD_COMBATREACH (float, scaled)

constexpr uintptr_t UNIT_MOVEMENT_OFFSET = 0x118;
constexpr uintptr_t MOVEMENT_POS_X = 0x10;
constexpr uintptr_t MOVEMENT_POS_Y = 0x14;
constexpr uintptr_t MOVEMENT_POS_Z = 0x18;

constexpr uintptr_t OBJMGR_MAP_ID_OFFSET = 0xCC;
constexpr uintptr_t MAP_DBC_DATA = 0x00C0DAA8;
constexpr uintptr_t MAP_DBC_MAX = 0x00C0DAAC;
constexpr uintptr_t MAP_DBC_MAP_TYPE_OFFSET = 0x08;
constexpr uint32_t MAP_TYPE_BATTLEGROUND = 3;

constexpr uintptr_t IS_IN_WORLD = 0xB4B424;
// The client's lua_State* (getContext 0x7040D0). 0x703BA0 lua_close()s it and stores 0
// (logout, /reload, back to the login screen); 0x7039E0 then creates the next one.
constexpr uintptr_t LUA_STATE = 0x00CEEF74;

constexpr uintptr_t PARTY_MEMBER_GUIDS = 0x00BC6F48;
constexpr uintptr_t RAID_ROSTER_ARRAY = 0x00B712A8;
constexpr uintptr_t RAID_ROSTER_COUNT = 0x00B713E0;
constexpr uintptr_t LEADER_GUID = 0x00BC75F8;
constexpr uintptr_t ROSTER_ENTRY_RANK = 0x0C;

constexpr uintptr_t FN_GET_OBJECT_BY_GUID = 0x464870;     // __stdcall(lo, hi) -> obj
constexpr uintptr_t FN_UNIT_GUID = 0x515970;              // __fastcall(unitId) -> u64
constexpr uintptr_t FN_GET_PLAYER_GUID = 0x00468550;      // __fastcall() -> u64
constexpr uintptr_t FN_CALL_SPELL_CAST_HANDLER = 0x5F8800; // __fastcall(obj) -> u8
constexpr uintptr_t FN_SCENE_END = 0x5A17A0;              // __thiscall(device)
constexpr uintptr_t FN_NAME_CACHE_LOOKUP = 0x0055F080;    // __thiscall(cache, 6 args)
constexpr uintptr_t NAME_CACHE_OBJ = 0x00C0E228;
constexpr uintptr_t FN_UNIT_GET_NAME = 0x609210;          // __thiscall(unit, out)
} // namespace addr

// ---------------------------------------------------------------------------
// Game helpers
// ---------------------------------------------------------------------------

struct Vec3 {
    float x, y, z;
};

namespace wow {

// WoW.exe is large-address-aware: objects can live above 2 GB once a client has used enough memory.
inline bool isValidPtr(uint32_t a) { return a >= 0x10000 && a < 0xFFFE0000; }

inline bool isInGame() { return rd<uint32_t>(addr::IS_IN_WORLD) != 0; }

inline uint64_t readGUID(uintptr_t a) {
    return ((uint64_t)rd<uint32_t>(a + 4) << 32) | rd<uint32_t>(a);
}

inline uint64_t unitGUID(const char *unit) {
    return fn<uint64_t(__fastcall *)(const char *)>(addr::FN_UNIT_GUID)(unit);
}

inline uint64_t getPlayerGUID() {
    return fn<uint64_t(__fastcall *)()>(addr::FN_GET_PLAYER_GUID)();
}

inline uint32_t getObjectByGUID(uint64_t guid) {
    if (guid == 0) return 0;
    if (rd<uint32_t>(addr::OBJECT_MANAGER_PTR) == 0) return 0;
    uint32_t r = fn<uint32_t(__stdcall *)(uint32_t, uint32_t)>(addr::FN_GET_OBJECT_BY_GUID)(
        (uint32_t)guid, (uint32_t)(guid >> 32));
    if (r != 0 && !isValidPtr(r)) return 0;
    return r;
}

inline uint32_t getLocalPlayer() {
    uint64_t g = unitGUID("player");
    return g ? getObjectByGUID(g) : 0;
}

inline uint32_t getDescriptor(uint32_t obj) {
    if (!isValidPtr(obj)) return 0;
    return rd<uint32_t>(obj + addr::OBJECT_DATA_OFFSET);
}

inline uint32_t getNpcFlags(uint32_t obj) {
    uint32_t d = getDescriptor(obj);
    return isValidPtr(d) ? rd<uint32_t>(d + addr::DESC_NPC_FLAGS) : 0;
}

inline bool isLootable(uint32_t obj) {
    uint32_t d = getDescriptor(obj);
    if (!isValidPtr(d)) return false;
    return (rd<uint32_t>(d + addr::DESC_UNIT_DYNAMIC_FLAGS) & addr::UNIT_DYNFLAG_LOOTABLE) != 0;
}

inline Vec3 getUnitPosition(uint32_t unit) {
    Vec3 v = {0, 0, 0};
    if (unit == 0) return v;
    uint32_t m = rd<uint32_t>(unit + addr::UNIT_MOVEMENT_OFFSET);
    if (m < 0x10000) return v;
    v.x = rd<float>(m + addr::MOVEMENT_POS_X);
    v.y = rd<float>(m + addr::MOVEMENT_POS_Y);
    v.z = rd<float>(m + addr::MOVEMENT_POS_Z);
    return v;
}

inline uint32_t getMapId() {
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    return om ? rd<uint32_t>(om + addr::OBJMGR_MAP_ID_OFFSET) : 0xFFFFFFFF;
}

inline bool isInBattleground() {
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    if (om == 0) return false;
    uint32_t map_id = rd<uint32_t>(om + addr::OBJMGR_MAP_ID_OFFSET);
    if (map_id > rd<uint32_t>(addr::MAP_DBC_MAX)) return false;
    uint32_t table = rd<uint32_t>(addr::MAP_DBC_DATA);
    if (table == 0) return false;
    uint32_t row = rd<uint32_t>(table + map_id * 4);
    if (row == 0) return false;
    return rd<uint32_t>(row + addr::MAP_DBC_MAP_TYPE_OFFSET) == addr::MAP_TYPE_BATTLEGROUND;
}

// True if the GUID is the local player or a party/raid member.
inline bool isInGroup(uint64_t guid) {
    if (guid == 0) return false;
    if (getPlayerGUID() == guid) return true;
    for (int i = 0; i < 4; i++) {
        uint64_t m = readGUID(addr::PARTY_MEMBER_GUIDS + i * 8);
        if (m != 0 && m == guid) return true;
    }
    uint32_t count = rd<uint32_t>(addr::RAID_ROSTER_COUNT);
    for (uint32_t j = 0; j < count && j < 40; j++) {
        uint32_t e = rd<uint32_t>(addr::RAID_ROSTER_ARRAY + j * 4);
        if (e != 0 && readGUID(e) == guid) return true;
    }
    return false;
}

inline const char *getNameByObject(uint32_t obj) {
    if (obj == 0 || !isValidPtr(obj)) return "";
    uint32_t d = rd<uint32_t>(obj + 8);
    if (d == 0 || !isValidPtr(d)) return "";
    uint32_t p = fn<uint32_t(__fastcall *)(uint32_t, uint32_t, uint32_t)>(addr::FN_UNIT_GET_NAME)(obj, 0, 0);
    return (p != 0 && isValidPtr(p)) ? (const char *)(uintptr_t)p : "";
}

// Resolve a GUID to a player/creature name ("" if unknown).
inline const char *getNameByGUID(uint64_t guid) {
    if (guid == 0) return "";
    uint32_t lo = (uint32_t)guid, hi = (uint32_t)(guid >> 32);
    if ((hi & 0xF0F00000) == 0) {
        uint32_t name_buf[2] = {0, 0};
        uint32_t r = fn<uint32_t(__fastcall *)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                                uint32_t, uint32_t)>(addr::FN_NAME_CACHE_LOOKUP)(
            addr::NAME_CACHE_OBJ, 0, lo, hi, (uint32_t)(uintptr_t)name_buf, 0, 0, 0);
        if (r != 0) return (const char *)(uintptr_t)r;
    } else {
        uint32_t obj = getObjectByGUID(guid);
        if (obj != 0) {
            const char *n = getNameByObject(obj);
            if (n && n[0]) return n;
        }
    }
    return "";
}

} // namespace wow
