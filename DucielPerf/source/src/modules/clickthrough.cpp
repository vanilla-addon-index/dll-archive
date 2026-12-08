// Clickthrough: priority raycast cascade for mouse targeting.
// Port of WeirdUtils src/clickthrough/clickthrough.zig + portal_filter.zig.
//
// Instead of picking the nearest object under the cursor, run up to three
// filtered raycasts in priority order, then the normal one:
//   1. lootable corpses   2. interactable game objects   3. interactable NPCs
// Filtering uses custom high bits in the raycast flags, checked in
// CheckObjectTypePermissions. Disabled in battlegrounds and for GMs.
// Also always ignores portals/rituals summoned by players outside your group
// (the server would reject the click anyway).
#include "../core/core.h"
#include "../core/game.h"
#include "modules.h"

namespace clickthrough {
volatile bool g_on = true;
namespace {

constexpr uintptr_t ADDR_WORLD_INTERSECTION_TEST = 0x480DF0;   // __thiscall(wf, start, end, flags, result)
constexpr uintptr_t ADDR_CHECK_OBJECT_TYPE_PERMS = 0x480780;   // __thiscall(ctx, objData, permFlags)
constexpr uintptr_t FN_CLNT_OBJ_MGR_OBJECT_PTR = 0x468460;     // __fastcall(typeMask, dbg, [lo, hi, code])

constexpr uint32_t NPC_INTERACT_MASK = 0x00007FFF;
constexpr uintptr_t DESC_PLAYER_FLAGS = 0x2F8;
constexpr uint32_t PLAYER_FLAG_GM = 0x08;
constexpr uintptr_t DESC_CREATED_BY = 0x06 * 4;

constexpr uint32_t FLAG_LOOT_ONLY = 0x01000000;
constexpr uint32_t FLAG_GO_ONLY = 0x02000000;
constexpr uint32_t FLAG_NPC_ONLY = 0x04000000;
constexpr uint32_t FLAG_CUSTOM_MASK = FLAG_LOOT_ONLY | FLAG_GO_ONLY | FLAG_NPC_ONLY;
constexpr uint32_t FLAG_PLAYERS = 0x10;

constexpr uint32_t TYPEMASK_UNIT = 0x09, TYPEMASK_PLAYER = 0x19, TYPEMASK_GAMEOBJECT = 0x21;
constexpr uint32_t GO_TYPE_CHAIR = 7, GO_TYPE_TEXT = 9, GO_TYPE_RITUAL = 18, GO_TYPE_SPELLCASTER = 22;

bool isGM() {
    uint32_t player = wow::getLocalPlayer();
    if (!player) return false;
    uint32_t d = wow::getDescriptor(player);
    return wow::isValidPtr(d) && (rd<uint32_t>(d + DESC_PLAYER_FLAGS) & PLAYER_FLAG_GM) != 0;
}

// Player-created ritual/portal whose creator is not in the group.
bool isForeignPlayerPortal(uint32_t desc) {
    uint64_t creator = wow::readGUID(desc + DESC_CREATED_BY);
    if (creator == 0) return false;
    if ((uint16_t)(creator >> 48) != 0x0000) return false; // NPC-created: allowed
    return !wow::isInGroup(creator);
}

typedef uint32_t(__fastcall *CheckObjTypeFn)(uint32_t ctx, int edx, uint32_t obj_data, uint32_t perm);
CheckObjTypeFn o_checkObjType;

uint32_t __fastcall checkObjTypeDetour(uint32_t ctx, int edx, uint32_t obj_data, uint32_t perm) {
    uint32_t original = o_checkObjType(ctx, edx, obj_data, perm & ~FLAG_CUSTOM_MASK);
    if (original == 0) return 0;

    uint32_t obj = fn<uint32_t(__fastcall *)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t)>(
        FN_CLNT_OBJ_MGR_OBJECT_PTR)(1, 0, rd<uint32_t>(obj_data + 0x18), rd<uint32_t>(obj_data + 0x1C), 0);
    if (!obj) return original;
    uint32_t desc = wow::getDescriptor(obj);
    if (!wow::isValidPtr(desc)) return original;
    uint32_t type_mask = rd<uint32_t>(desc + 0x08);

    if (type_mask == TYPEMASK_GAMEOBJECT) {
        uint32_t go_type = rd<uint32_t>(desc + addr::DESC_GO_TYPE);
        if ((go_type == GO_TYPE_RITUAL || go_type == GO_TYPE_SPELLCASTER) && isForeignPlayerPortal(desc)) return 0;
    }

    if ((perm & FLAG_CUSTOM_MASK) == 0) return original;

    if (perm & FLAG_LOOT_ONLY) {
        if (type_mask != TYPEMASK_UNIT || !wow::isLootable(obj)) return 0;
        return original;
    }
    if (perm & FLAG_GO_ONLY) {
        if (type_mask != TYPEMASK_GAMEOBJECT) return 0;
        uint32_t go_type = rd<uint32_t>(desc + addr::DESC_GO_TYPE);
        if (go_type == GO_TYPE_TEXT || go_type == GO_TYPE_CHAIR) return 0;
        if (fn<uint8_t(__fastcall *)(uint32_t)>(addr::FN_CALL_SPELL_CAST_HANDLER)(obj) == 0) return 0;
        return original;
    }
    if (perm & FLAG_NPC_ONLY) {
        if (type_mask != TYPEMASK_UNIT && type_mask != TYPEMASK_PLAYER) return 0;
        if ((wow::getNpcFlags(obj) & NPC_INTERACT_MASK) == 0) return 0;
        return original;
    }
    return original;
}

typedef uint32_t(__fastcall *WorldIntersectFn)(uint32_t wf, int edx, uint32_t start, uint32_t end, uint32_t flags,
                                                uint32_t result);
WorldIntersectFn o_worldIntersect;

uint32_t __fastcall worldIntersectDetour(uint32_t wf, int edx, uint32_t start, uint32_t end, uint32_t flags,
                                         uint32_t result) {
    if (!g_on || (flags & FLAG_CUSTOM_MASK) != 0 || wow::isInBattleground() || isGM())
        return o_worldIntersect(wf, edx, start, end, flags, result);

    // A hit type of 2 means an object was hit.
    if (o_worldIntersect(wf, edx, start, end, (flags | FLAG_LOOT_ONLY) & ~FLAG_PLAYERS, result) == 2) return 2;
    if (o_worldIntersect(wf, edx, start, end, flags | FLAG_GO_ONLY, result) == 2) return 2;
    if (o_worldIntersect(wf, edx, start, end, (flags | FLAG_NPC_ONLY) & ~FLAG_PLAYERS, result) == 2) return 2;
    return o_worldIntersect(wf, edx, start, end, flags, result);
}

} // namespace

bool install() {
    if (!module_mutex_acquire("clickthrough")) return false;
    bool ok = hook(ADDR_CHECK_OBJECT_TYPE_PERMS, &checkObjTypeDetour, &o_checkObjType, "CheckObjectTypePermissions");
    ok &= hook(ADDR_WORLD_INTERSECTION_TEST, &worldIntersectDetour, &o_worldIntersect, "WorldIntersectionTest");
    return ok;
}

} // namespace clickthrough
