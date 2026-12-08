// Transmog Fix: coalesces the server's transmog durability updates.
// Port of WeirdUtils src/transmogfix/transmogfix.zig.
//
// When transmogged gear loses durability (e.g. on death), the server sends a
// clear -> durability -> restore triple for each slot's visible item. Each
// clear/restore makes the client rebuild the character model, causing frame
// drops. This blocks the clear/restore pairs (keeping the durability change)
// and skips redundant appearance refreshes.
//
// Hooks: SetBlock (descriptor writes), RefreshVisualAppearance, and the
// shared per-frame SceneEnd for timeouts.
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "modules.h"

namespace transmogfix {
namespace {

constexpr uintptr_t ADDR_UPDATE_INV_ALERTS = 0x4c7ee0;         // __cdecl()
constexpr uintptr_t ADDR_REFRESH_APPEARANCE = 0x60afb0;        // __fastcall(unit)
constexpr uintptr_t ADDR_REFRESH_EQUIPMENT_DISPLAY = 0x60ABE0; // __fastcall(unit)
constexpr uintptr_t ADDR_SET_BLOCK = 0x6142E0;                 // __thiscall(obj, index, value)
constexpr uintptr_t ADDR_REFRESH_VISUAL_APPEARANCE = 0x5fb880; // __thiscall(unit, a, b, force)

constexpr uint32_t PLAYER_VISIBLE_ITEM_1_0 = 0x0F8;
constexpr uint32_t VISIBLE_ITEM_STRIDE = 0x0C;
constexpr uint32_t ITEM_FIELD_DURABILITY = 0x2E;
constexpr uint32_t PLAYER_FIELD_INV_SLOT_HEAD = 0x1DA;
constexpr uint32_t PLAYER_INV_SLOT_HEAD_BYTES = PLAYER_FIELD_INV_SLOT_HEAD * 4;
constexpr uint32_t OTHER_PLAYER_TIMEOUT_MS = 100;
constexpr uint32_t LOCAL_PLAYER_CLEANUP_MS = 5000;
constexpr uint32_t DISPLAY_ID_BOX = 4;
constexpr uintptr_t UNIT_CACHED_MODELDATA_OFFSET = 0xb34;
constexpr uintptr_t DISPLAY_INFO_TABLE_PTR = 0x00c0de90;
constexpr int SLOTS = 19;

// --- State ------------------------------------------------------------------------

struct LocalPending {
    uint32_t original_visible_item, timestamp, captured_durability;
    bool active, has_durability;
};
LocalPending g_local[SLOTS];
int g_local_count;

constexpr uint32_t OTHER_PENDING_SIZE = 1031;
struct OtherPending {
    uint64_t guid;
    int32_t slot;
    uint32_t timestamp, unit_ptr;
    bool active;
};
OtherPending g_other[OTHER_PENDING_SIZE];
int g_other_count;

constexpr uint32_t UNIT_CACHE_SIZE = 64;
struct UnitVisualState {
    uint64_t guid;
    uint32_t last_seen;
    uint32_t visible_items[SLOTS];
    uint32_t clear_timestamp[SLOTS];
    bool has_pending_clear;
};
UnitVisualState g_unit_cache[UNIT_CACHE_SIZE];

struct CachedPlayer {
    uint64_t local_guid;
    uint32_t player_obj, player_desc;
    uint64_t equipped_guids[SLOTS];
    uint32_t visible_items[SLOTS];
    bool valid;
};
CachedPlayer g_cache;

typedef uint32_t(__fastcall *SetBlockFn)(uint32_t obj, int edx, uint32_t index, uint32_t value);
SetBlockFn o_setBlock;
typedef void(__fastcall *RefreshFn)(uint32_t unit, int edx, uint32_t a, uint32_t b, uint32_t force);
RefreshFn o_refresh;

// --- Helpers --------------------------------------------------------------------------

void updateInventoryAlertStates() { fn<void(__cdecl *)()>(ADDR_UPDATE_INV_ALERTS)(); }
void refreshAppearanceAndEquipment(uint32_t u) { fn<void(__fastcall *)(uint32_t)>(ADDR_REFRESH_APPEARANCE)(u); }
void refreshEquipmentDisplay(uint32_t u) { fn<void(__fastcall *)(uint32_t)>(ADDR_REFRESH_EQUIPMENT_DISPLAY)(u); }

uint32_t visibleItemField(uint32_t slot) { return PLAYER_VISIBLE_ITEM_1_0 + slot * VISIBLE_ITEM_STRIDE; }

bool cachePlayerState() {
    uint64_t me = wow::unitGUID("player");
    if (me == 0) return g_cache.valid = false;
    uint32_t obj = wow::getObjectByGUID(me);
    if (obj == 0 || (obj & 1)) return g_cache.valid = false;
    if (g_cache.valid && g_cache.player_obj == obj) return true;

    g_cache.valid = false;
    g_cache.local_guid = me;
    g_cache.player_obj = obj;
    g_cache.player_desc = rd<uint32_t>(obj + 0x8);
    if (g_cache.player_desc == 0 || (g_cache.player_desc & 1)) return false;
    for (uint32_t i = 0; i < SLOTS; i++) {
        g_cache.equipped_guids[i] = rd<uint64_t>(g_cache.player_desc + PLAYER_INV_SLOT_HEAD_BYTES + (i + 5) * 8);
        g_cache.visible_items[i] = rd<uint32_t>(g_cache.player_desc + visibleItemField(i) * 4);
    }
    return g_cache.valid = true;
}

void writeItemDurability(int slot, uint32_t durability) {
    uint64_t guid = g_cache.equipped_guids[slot];
    if (!guid) return;
    uint32_t item = wow::getObjectByGUID(guid);
    if (item == 0 || (item & 1)) return;
    uint32_t desc = rd<uint32_t>(item + 0x8);
    if (desc == 0 || (desc & 1)) return;
    wr<uint32_t>(desc + ITEM_FIELD_DURABILITY * 4, durability);
}

uint64_t unitGuidOf(uint32_t unit) {
    if (!unit) return 0;
    uint32_t d = rd<uint32_t>(unit + 0x8);
    if (d == 0 || (d & 1)) return 0;
    return rd<uint64_t>(d);
}

bool isPlayerGuid(uint64_t g) { return (uint16_t)(g >> 48) == 0x0000; }

bool isLocalPlayerObject(uint32_t obj) {
    uint64_t me = wow::unitGUID("player");
    return me != 0 && unitGuidOf(obj) == me;
}

int findSlotForItemObject(uint32_t obj) {
    uint64_t me = wow::unitGUID("player");
    if (!me) return -1;
    uint32_t player = wow::getObjectByGUID(me);
    if (player == 0 || (player & 1)) return -1;
    uint32_t desc = rd<uint32_t>(player + 0x8);
    if (desc == 0 || (desc & 1)) return -1;
    for (uint32_t i = 0; i < SLOTS; i++) {
        uint64_t g = rd<uint64_t>(desc + PLAYER_INV_SLOT_HEAD_BYTES + (i + 5) * 8);
        if (g && wow::getObjectByGUID(g) == obj) return (int)i;
    }
    return -1;
}

uint32_t readVisibleItem(uint32_t unit, uint32_t slot) {
    if (!unit || slot >= SLOTS) return 0;
    uint32_t d = rd<uint32_t>(unit + 0x8);
    if (d == 0 || (d & 1)) return 0;
    return rd<uint32_t>(d + visibleItemField(slot) * 4);
}

void readVisibleItems(uint32_t unit, uint32_t out[SLOTS]) {
    for (uint32_t i = 0; i < SLOTS; i++) out[i] = readVisibleItem(unit, i);
}

UnitVisualState *getUnitCache(uint64_t guid) {
    int empty = -1;
    uint32_t oldest = 0, oldest_time = 0xFFFFFFFF;
    for (uint32_t i = 0; i < UNIT_CACHE_SIZE; i++) {
        if (g_unit_cache[i].guid == guid) return &g_unit_cache[i];
        if (g_unit_cache[i].guid == 0 && empty < 0) empty = (int)i;
        if (g_unit_cache[i].last_seen < oldest_time) {
            oldest_time = g_unit_cache[i].last_seen;
            oldest = i;
        }
    }
    uint32_t s = empty >= 0 ? (uint32_t)empty : oldest;
    memset(&g_unit_cache[s], 0, sizeof g_unit_cache[s]);
    g_unit_cache[s].guid = guid;
    return &g_unit_cache[s];
}

// --- Other-player pending table (open addressing) ----------------------------------------

uint32_t hashGuidSlot(uint64_t guid, int32_t slot) {
    uint64_t h = guid ^ ((uint64_t)(int64_t)slot * 2654435761ull);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return (uint32_t)(h % OTHER_PENDING_SIZE);
}

// Slot to insert into (existing entry or first free), or -1.
int findOtherSlot(uint64_t guid, int32_t slot) {
    uint32_t idx = hashGuidSlot(guid, slot);
    for (uint32_t p = 0; p < 32; p++) {
        uint32_t i = (idx + p) % OTHER_PENDING_SIZE;
        if (!g_other[i].active) return (int)i;
        if (g_other[i].guid == guid && g_other[i].slot == slot) return (int)i;
    }
    return -1;
}

// Existing active entry, or -1.
int findOtherEntry(uint64_t guid, int32_t slot) {
    uint32_t idx = hashGuidSlot(guid, slot);
    for (uint32_t p = 0; p < 32; p++) {
        uint32_t i = (idx + p) % OTHER_PENDING_SIZE;
        if (!g_other[i].active) return -1;
        if (g_other[i].guid == guid && g_other[i].slot == slot) return (int)i;
    }
    return -1;
}

void endLocal(int slot) {
    g_local[slot].active = false;
    g_local[slot].has_durability = false;
    g_local_count--;
}

void markRefreshed(uint32_t unit) {
    refreshAppearanceAndEquipment(unit);
    wr<uint32_t>(unit + 0xccc, 1);
    wr<uint32_t>(unit + 0xcd0, 1);
}

// --- Timeouts (per frame) ------------------------------------------------------------------

void processTimeouts(uint32_t now) {
    // Local player: safety net for stuck pending state.
    if (g_local_count > 0) {
        for (int s = 0; s < SLOTS; s++)
            if (g_local[s].active && now - g_local[s].timestamp >= LOCAL_PLAYER_CLEANUP_MS) endLocal(s);
    }

    // Other players: a blocked clear with no restore within 100 ms was a real
    // unequip: apply it and refresh the model.
    if (g_other_count <= 0) return;
    struct UnitSlots {
        uint32_t unit;
    } units[16];
    uint32_t unit_count = 0;
    int remaining = g_other_count;
    for (uint32_t i = 0; i < OTHER_PENDING_SIZE && remaining > 0; i++) {
        if (!g_other[i].active) continue;
        remaining--;
        if (now - g_other[i].timestamp < OTHER_PLAYER_TIMEOUT_MS) continue;
        uint32_t unit = wow::getObjectByGUID(g_other[i].guid); // re-resolve: may have despawned
        if (unit != 0 && (unit & 1) == 0) {
            o_setBlock(unit, 0, visibleItemField((uint32_t)g_other[i].slot), 0);
            bool known = false;
            for (uint32_t j = 0; j < unit_count; j++)
                if (units[j].unit == unit) known = true;
            if (!known && unit_count < 16) units[unit_count++].unit = unit;
        }
        g_other[i].active = false;
        g_other_count--;
    }

    for (uint32_t i = 0; i < unit_count; i++) {
        uint32_t unit = units[i].unit;
        // Point the cached model data at the BOX display so the game decides
        // the display changed, then refresh equipment.
        uint32_t table = rd<uint32_t>(DISPLAY_INFO_TABLE_PTR);
        uint32_t box = table ? rd<uint32_t>(table + DISPLAY_ID_BOX * 4) : 0;
        if (box) {
            wr<uint32_t>(unit + UNIT_CACHED_MODELDATA_OFFSET, box);
            refreshEquipmentDisplay(unit);
        } else {
            o_refresh(unit, 0, 0, 0, 1);
        }
    }
}

// --- Hook: SetBlock -----------------------------------------------------------------------

uint32_t __fastcall setBlockDetour(uint32_t obj, int edx, uint32_t index, uint32_t value) {
    // VISIBLE_ITEM writes
    if (index >= PLAYER_VISIBLE_ITEM_1_0 && index < PLAYER_VISIBLE_ITEM_1_0 + SLOTS * VISIBLE_ITEM_STRIDE &&
        (index - PLAYER_VISIBLE_ITEM_1_0) % VISIBLE_ITEM_STRIDE == 0) {
        uint32_t slot = (index - PLAYER_VISIBLE_ITEM_1_0) / VISIBLE_ITEM_STRIDE;
        if (!g_cache.valid) cachePlayerState();
        uint32_t now = GetTickCount();

        if (isLocalPlayerObject(obj)) {
            if (!g_cache.valid || g_cache.player_obj != obj) cachePlayerState();
            // Read the live descriptor: other DLLs may write it directly.
            uint32_t current = readVisibleItem(obj, slot);
            LocalPending &lp = g_local[slot];
            if (value == 0 && current != 0) {
                if (g_cache.valid && g_cache.equipped_guids[slot] == 0) return o_setBlock(obj, edx, index, value);
                if (!lp.active) g_local_count++;
                lp.original_visible_item = current;
                lp.timestamp = now;
                lp.active = true;
                lp.has_durability = false;
                return 1; // block the clear
            }
            if (value != 0 && lp.active) {
                if (value == lp.original_visible_item) {
                    if (lp.has_durability) {
                        if (lp.captured_durability != 0) {
                            writeItemDurability((int)slot, lp.captured_durability);
                        } else {
                            endLocal((int)slot); // broken item: let the visual update through
                            return o_setBlock(obj, edx, index, value);
                        }
                    }
                    endLocal((int)slot);
                    updateInventoryAlertStates();
                    return 1; // block the restore: coalesced
                }
                endLocal((int)slot); // different item: real gear change
            }
        } else {
            uint64_t guid = unitGuidOf(obj);
            if (guid != 0 && isPlayerGuid(guid)) {
                int idx = findOtherEntry(guid, (int32_t)slot);
                if (value == 0) {
                    if (readVisibleItem(obj, slot) != 0) {
                        int ni = findOtherSlot(guid, (int32_t)slot);
                        if (ni >= 0) {
                            if (!g_other[ni].active) g_other_count++;
                            g_other[ni].guid = guid;
                            g_other[ni].slot = (int32_t)slot;
                            g_other[ni].timestamp = now;
                            g_other[ni].unit_ptr = obj;
                            g_other[ni].active = true;
                            return 1; // block the clear
                        }
                    }
                } else if (idx >= 0 && g_other[idx].active) {
                    uint32_t elapsed = now - g_other[idx].timestamp;
                    g_other[idx].active = false;
                    g_other_count--;
                    if (elapsed < OTHER_PLAYER_TIMEOUT_MS && value == readVisibleItem(obj, slot))
                        return 1; // block the restore: coalesced
                }
            }
        }
    }

    // Durability writes for a pending local slot: capture and block.
    if (index == ITEM_FIELD_DURABILITY) {
        int s = findSlotForItemObject(obj);
        if (s >= 0 && g_local[s].active) {
            g_local[s].captured_durability = value;
            g_local[s].has_durability = true;
            g_local[s].timestamp = GetTickCount();
            return 1;
        }
    }

    // INV_SLOT writes: keep the equipped-GUID cache current and detect real unequips.
    if (index >= PLAYER_FIELD_INV_SLOT_HEAD && index < PLAYER_FIELD_INV_SLOT_HEAD + 48) {
        uint32_t off = index - PLAYER_FIELD_INV_SLOT_HEAD;
        int equip_slot = (int)(off / 2) - 5;
        bool low_word = (off % 2) == 0;
        if (equip_slot >= 0 && equip_slot < SLOTS && isLocalPlayerObject(obj)) {
            if (g_cache.valid) {
                uint64_t cur = g_cache.equipped_guids[equip_slot];
                g_cache.equipped_guids[equip_slot] = low_word ? ((cur & 0xFFFFFFFF00000000ull) | value)
                                                              : ((cur & 0xFFFFFFFFull) | ((uint64_t)value << 32));
            }
            if (low_word && value == 0 && g_local[equip_slot].active) {
                // Real unequip: replay the clear we blocked.
                o_setBlock(obj, edx, visibleItemField((uint32_t)equip_slot), 0);
                endLocal(equip_slot);
            }
        }
    }

    return o_setBlock(obj, edx, index, value);
}

// --- Hook: RefreshVisualAppearance -------------------------------------------------------

void __fastcall refreshDetour(uint32_t unit, int edx, uint32_t a, uint32_t b, uint32_t force) {
    uint64_t guid = unitGuidOf(unit);
    if (guid == 0 || !isPlayerGuid(guid)) return o_refresh(unit, edx, a, b, force);

    // Local player with blocked updates pending: skip the expensive refresh.
    if (g_cache.valid && guid == g_cache.local_guid && g_local_count > 0) {
        markRefreshed(unit);
        return;
    }

    uint32_t now = GetTickCount();
    uint32_t current[SLOTS];
    readVisibleItems(unit, current);
    UnitVisualState *st = getUnitCache(guid);
    st->last_seen = now;

    int cleared = 0, restored = 0;
    bool all_restores_in_time = true;
    for (int s = 0; s < SLOTS; s++) {
        uint32_t cached = st->visible_items[s], cur = current[s];
        if (cached == cur) continue;
        if (cur == 0 && cached != 0) {
            cleared++;
            st->clear_timestamp[s] = now;
        } else if (cur != 0 && cached == 0 && st->clear_timestamp[s] != 0) {
            if (now - st->clear_timestamp[s] < OTHER_PLAYER_TIMEOUT_MS) restored++;
            else all_restores_in_time = false;
            st->clear_timestamp[s] = 0;
        } else if (cur != 0 && cached == 0) {
            all_restores_in_time = false;
        } else {
            all_restores_in_time = false;
            st->clear_timestamp[s] = 0;
        }
    }
    memcpy(st->visible_items, current, sizeof current);
    st->has_pending_clear = false;
    for (int s = 0; s < SLOTS; s++) {
        if (!st->clear_timestamp[s]) continue;
        if (now - st->clear_timestamp[s] >= OTHER_PLAYER_TIMEOUT_MS) st->clear_timestamp[s] = 0;
        else st->has_pending_clear = true;
    }

    if (restored > 0 && cleared == 0 && all_restores_in_time) {
        markRefreshed(unit);
        if (g_cache.valid && guid == g_cache.local_guid) updateInventoryAlertStates();
        return;
    }
    o_refresh(unit, edx, a, b, force);
}

} // namespace

void onSceneEnd() {
    if (g_local_count > 0 || g_other_count > 0) processTimeouts(GetTickCount());
}

bool install() {
    // Legacy mutex name: the standalone transmogfix.dll predates WeirdUtils' naming.
    if (!module_mutex_acquire("transmogfix", "TransmogCoalesceHook")) return false;
    bool ok = hook(ADDR_SET_BLOCK, &setBlockDetour, &o_setBlock, "SetBlock");
    ok &= hook(ADDR_REFRESH_VISUAL_APPEARANCE, &refreshDetour, &o_refresh, "RefreshVisualAppearance");
    return ok;
}

} // namespace transmogfix
