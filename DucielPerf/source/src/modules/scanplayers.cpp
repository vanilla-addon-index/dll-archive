// DP_ScanPlayers(out [, range [, filter]]) -> n (1.3): the players around you in one call, for
// proximity windows (BigWigs measured each raid member apart, ten times a second).
//
// out[1..n] = { guid, name, dist, reach, dead, x, y, z }, in the client's object order (not
// sorted); the tables already in out are reused, entries past n are left as they are. You are
// never listed. Only players the client has an object for (in sight): the others have no position.
//  - dist: centre to centre, in three axes. UnitXP_SP3's distanceBetween gives edge to edge by
//    default: max(0, dist - reach), with reach = the two combat reaches added.
//  - range (default 50): on dist, so centre to centre too.
//  - filter: a table whose keys are names (exact) or "0x..." GUIDs. Compared before anything is
//    pushed: no string is made for a player left out.
//  - dead: as UnitIsDeadOrGhost (feigned death included), for players outside the group too.
// A bad argument: 0, no error.
#include "scanplayers.h"

#include "../core/lua.h"
#include "scanplayers_lua.h"

namespace scanplayers {
namespace {

constexpr uint32_t TYPE_PLAYER = 4;
constexpr uintptr_t NEXT_OBJECT = 0x3C;
constexpr uintptr_t VT_GET_POSITION = 0x14; // __thiscall(unit, Vec3 *out) -> out: in the world, on a boat too
constexpr uintptr_t DESC_HEALTH = 0x16 * 4;
constexpr uintptr_t DESC_PLAYER_FLAGS = 0xBE * 4;
constexpr uint32_t DYNFLAG_DEAD = 0x20, PLAYER_FLAG_GHOST = 0x10;

struct ClientApi {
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

bool read(uint32_t obj, Player *p) {
    const uint32_t d = wow::getDescriptor(obj);
    if (!wow::isValidPtr(d)) return false;
    Vec3 v = {0, 0, 0};
    fn<Vec3 *(__thiscall *)(uint32_t, Vec3 *)>(rd<uint32_t>(rd<uint32_t>(obj) + VT_GET_POSITION))(obj, &v);
    const float reach = rd<float>(d + addr::DESC_UNIT_COMBAT_REACH);
    p->guid = rd<uint64_t>(obj + addr::OBJECT_GUID_OFFSET);
    p->x = v.x, p->y = v.y, p->z = v.z;
    p->reach = reach > 0 ? reach : 0;
    p->dead = (int32_t)rd<uint32_t>(d + DESC_HEALTH) <= 0 ||
              (rd<uint32_t>(d + addr::DESC_UNIT_DYNAMIC_FLAGS) & DYNFLAG_DEAD) ||
              (rd<uint32_t>(d + DESC_PLAYER_FLAGS) & PLAYER_FLAG_GHOST);
    return true;
}

struct Objects {
    uint32_t cur = 0, following = 0;
    bool begin(Player *me) {
        const uint32_t om = rd<uint32_t>(addr::OBJECT_MANAGER_PTR), player = wow::getLocalPlayer();
        if (!om || !player || !read(player, me)) return false;
        following = rd<uint32_t>(om + addr::OBJECT_LIST_OFFSET);
        return true;
    }
    bool next(Player *p) {
        while (following != 0 && (following & 1) == 0 && wow::isValidPtr(following)) {
            cur = following;
            following = rd<uint32_t>(cur + NEXT_OBJECT);
            if (rd<uint32_t>(cur + addr::OBJECT_TYPE_OFFSET) == TYPE_PLAYER && read(cur, p)) return true;
        }
        return false;
    }
    const char *name() const { return wow::getNameByObject(cur); }
};

int __fastcall luaScanPlayers(lua_State L) {
    static Filter filter; // kept between calls: no allocation once grown
    Objects objects;
    return scan<ClientApi>(L, objects, filter);
}

} // namespace

void registerLua() { lua::registerFunction("DP_ScanPlayers", &luaScanPlayers); }

} // namespace scanplayers
