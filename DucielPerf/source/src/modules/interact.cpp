// Interact: InteractNearest(autoloot) and LootAllCorpses([max]).
// Port of WeirdUtils src/interact/interact.zig.
#include <math.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "modules.h"

namespace interact {
namespace {

constexpr uintptr_t FN_RIGHT_CLICK_UNIT = 0x60BEA0;   // __thiscall(unit, autoloot)
constexpr uintptr_t FN_RIGHT_CLICK_OBJECT = 0x5F8660; // __thiscall(object, autoloot)
constexpr uintptr_t FN_SET_TARGET = 0x493540;         // __stdcall(guidLo, guidHi)
constexpr uintptr_t LOOT_GUID_LO = 0x00B71B48;
constexpr uintptr_t LOOT_GUID_HI = 0x00B71B4C;

constexpr uint32_t TYPE_UNIT = 3, TYPE_PLAYER = 4, TYPE_GAME_OBJECT = 5;
constexpr float MAX_RANGE = 5.0f;
constexpr int MAX_LOOT_QUEUE = 100;

// Game objects that must never be auto-interacted with.
const uint32_t BLACKLIST[] = {179830, 179831, 179785, 179786};

struct Pos {
    float y, x, z;
};

Pos unitPos(uint32_t unit) { return {rd<float>(unit + 0x9B8), rd<float>(unit + 0x9BC), rd<float>(unit + 0x9C0)}; }

Pos objectPos(uint32_t obj) {
    uint32_t p = rd<uint32_t>(obj + 0x110);
    return {rd<float>(p + 0x24), rd<float>(p + 0x28), rd<float>(p + 0x2C)};
}

float dist(Pos a, Pos b) {
    float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

int32_t unitHealth(uint32_t u) { return rd<int32_t>(rd<uint32_t>(u + 0x8) + 0x58); }
bool unitLootable(uint32_t u) { return (rd<int32_t>(rd<uint32_t>(u + 0x8) + 0x23C) & 1) != 0; }
bool unitSkinnable(uint32_t u) { return (rd<int32_t>(rd<uint32_t>(u + 0x8) + 0xB8) & 0x4000000) != 0; }

bool blacklisted(uint32_t id) {
    for (uint32_t b : BLACKLIST)
        if (b == id) return true;
    return false;
}

void setTarget(uint64_t guid) {
    fn<void(__stdcall *)(uint32_t, uint32_t)>(FN_SET_TARGET)((uint32_t)guid, (uint32_t)(guid >> 32));
}

void rightClick(uint32_t ptr, int32_t autoloot, uintptr_t func) {
    fn<void(__fastcall *)(uint32_t, int, int32_t)>(func)(ptr, 0, autoloot);
}

uint32_t objectListFirst() {
    return rd<uint32_t>(rd<uint32_t>(addr::OBJECT_MANAGER_PTR) + addr::OBJECT_LIST_OFFSET);
}
uint32_t objectListNext(uint32_t cur) { return rd<uint32_t>(cur + 0x3C); }

uint32_t localPlayer() {
    uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR);
    return wow::getObjectByGUID(rd<uint64_t>(om + addr::LOCAL_PLAYER_GUID_OFFSET));
}

// --- InteractNearest ---------------------------------------------------------------

int __fastcall luaInteractNearest(lua_State L) {
    if (!wow::isInGame()) return 0;
    if (!lua::isnumber(L, 1)) {
        lua::error(L, "Usage: InteractNearest(autoloot)");
        return 0;
    }
    uint32_t player = localPlayer();
    if (!player) return 0;
    Pos pp = unitPos(player);

    float best = 1000.0f;
    uint32_t candidate = 0;
    for (uint32_t cur = objectListFirst(); cur != 0 && (cur & 1) == 0; cur = objectListNext(cur)) {
        uint32_t ptr = wow::getObjectByGUID(rd<uint64_t>(cur + 0x30));
        if (!ptr) continue;
        uint32_t type = rd<uint32_t>(ptr + 0x14);

        // Skip player-summoned objects (totems, pets...).
        uint64_t summoner_guid = rd<uint64_t>(rd<uint32_t>(ptr + 0x8) + 0x30);
        if (summoner_guid) {
            uint32_t summoner = wow::getObjectByGUID(summoner_guid);
            if (summoner && rd<uint32_t>(summoner + 0x14) == TYPE_PLAYER) continue;
        }

        Pos op;
        if (type == TYPE_UNIT) op = unitPos(cur);
        else if (type == TYPE_GAME_OBJECT) op = objectPos(cur);
        else continue;

        float d = dist(op, pp);
        if (d > MAX_RANGE || d >= best) continue;
        if (type == TYPE_UNIT) {
            int32_t hp = unitHealth(cur);
            if (hp > 0 || unitLootable(cur) || unitSkinnable(cur)) {
                best = d;
                candidate = cur;
            }
        } else if (!blacklisted(rd<uint32_t>(ptr + 0x294))) {
            best = d;
            candidate = cur;
        }
    }
    if (!candidate) return 0;

    uint64_t guid = rd<uint64_t>(candidate + 0x30);
    uint32_t ptr = wow::getObjectByGUID(guid);
    int32_t autoloot = (int32_t)lua::tonumber(L, 1);
    if (ptr && rd<uint32_t>(ptr + 0x14) == TYPE_UNIT) {
        setTarget(guid);
        rightClick(candidate, autoloot, FN_RIGHT_CLICK_UNIT);
    } else if (ptr) {
        rightClick(ptr, autoloot, FN_RIGHT_CLICK_OBJECT);
    }
    return 1;
}

// --- LootAllCorpses ------------------------------------------------------------------
// Queues nearby lootable corpses and loots them one after another from the
// per-frame hook, waiting for each loot window to close.

uint64_t g_queue[MAX_LOOT_QUEUE];
int g_count, g_index;
bool g_active;
uint32_t g_last_interact, g_next_delay;

void interactNextCorpse() {
    while (g_index < g_count) {
        uint64_t guid = g_queue[g_index++];
        uint32_t ptr = wow::getObjectByGUID(guid);
        if (!ptr || rd<uint32_t>(ptr + 0x14) != TYPE_UNIT) continue;
        if (unitHealth(ptr) != 0 || !unitLootable(ptr)) continue;
        setTarget(guid);
        rightClick(ptr, 1, FN_RIGHT_CLICK_UNIT);
        uint32_t now = GetTickCount();
        g_last_interact = now;
        g_next_delay = 300 + (now * 2654435761u) % 101; // 300 ms + jitter
        return;
    }
    g_active = false;
}

int __fastcall luaLootAllCorpses(lua_State L) {
    if (!wow::isInGame()) return 0;
    int max = lua::isnumber(L, 1) ? (int)lua::tonumber(L, 1) : MAX_LOOT_QUEUE;
    if (max > MAX_LOOT_QUEUE) max = MAX_LOOT_QUEUE;

    g_count = g_index = 0;
    g_active = false;
    uint32_t player = localPlayer();
    if (!player) return 0;
    Pos pp = unitPos(player);

    for (uint32_t cur = objectListFirst(); cur != 0 && (cur & 1) == 0 && g_count < max; cur = objectListNext(cur)) {
        uint64_t guid = rd<uint64_t>(cur + 0x30);
        uint32_t ptr = wow::getObjectByGUID(guid);
        if (!ptr || rd<uint32_t>(ptr + 0x14) != TYPE_UNIT) continue;
        if (dist(unitPos(cur), pp) > MAX_RANGE) continue;
        if (unitHealth(cur) == 0 && unitLootable(cur)) g_queue[g_count++] = guid;
    }
    if (g_count == 0) return 0;
    g_active = true;
    interactNextCorpse();
    return 0;
}

} // namespace

void onSceneEnd() {
    if (!g_active) return;
    uint32_t elapsed = GetTickCount() - g_last_interact;
    if (rd<uint32_t>(LOOT_GUID_LO) != 0 || rd<uint32_t>(LOOT_GUID_HI) != 0) {
        // Loot window open: give auto-loot time, then move on (e.g. unique items).
        if (elapsed > 1500) interactNextCorpse();
        return;
    }
    if (elapsed >= g_next_delay) interactNextCorpse();
}

bool install() { return module_mutex_acquire("interact"); }

void registerLua() {
    lua::registerFunction("InteractNearest", &luaInteractNearest);
    lua::registerFunction("LootAllCorpses", &luaLootAllCorpses);
}

} // namespace interact
