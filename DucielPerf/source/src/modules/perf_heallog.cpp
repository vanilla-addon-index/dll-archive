// Vampirism heal log lines hidden (0.9.67, setting vamp_hide, default 0 = off; 1 = on;
// -1 = not installed).
//
// OctoWoW's server now sends a heal log message (SMSG_SPELLHEALLOG 0x150) for every
// Vampirism proc: one per hit per Vampirism item, for every player in range. In AoE
// pulls that is hundreds of messages a second, each one a combat log line (the game's
// CHAT_MSG_SPELL_* events, or ClassicAPI's COMBAT_LOG_EVENT for pfUI's log), the
// handlers of every combat log addon and, with SuperWoW, a green heal number.
//
//   0x537AA0  NetClient::ProcessMessage __thiscall(client, tick, CDataStore*), ret 8.
//             ClassicAPI detours it and builds COMBAT_LOG_EVENT from the message there;
//             nampower detours the heal log handler 0x5E89C0 itself. Both run before
//             the game's handler, so the message is dropped before ProcessMessage:
//   0x537CA0  call ProcessMessage in NetClient's receive method (each world message)
//   0x603DA6  call ProcessMessage for the messages packed inside another message
//   0xC0D788  Spell.dbc rows by id, 0xC0D78C its highest id; a row's name is
//             [row + 0x1E0 + 4 * [0xC0E080]] (locale index), as read at 0x4B3A4B.
//
// The two calls go to filterDetour (callsite_core.h: another DLL's redirect of the
// same call is chained through). With the setting on, a heal message whose spell is
// named "Vampirism" is not passed on: no combat log line, no event, no heal number.
// Health is not touched (it comes with the unit's update fields); other heals and
// every other message go through unchanged.
//
// 0.9.67 first hooked the handler 0x5E89C0: the game's own lines went, but ClassicAPI
// had already turned the message into a COMBAT_LOG_EVENT, so pfUI's log still showed it.
//
// Lua: DucielPerf_HideVampirism([0|1]) -> on, heal messages seen, hidden.
#include <windows.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "callsite_core.h"
#include "heallog_core.h"
#include "perf.h"

namespace perf {

Switch g_sw_heallog;

namespace {

constexpr uintptr_t PROCESS_MESSAGE = 0x537AA0;
constexpr uint16_t SMSG_SPELLHEALLOG = 0x150;
constexpr uintptr_t SPELL_ROWS = 0xC0D788, SPELL_MAX_ID = 0xC0D78C, LOCALE_INDEX = 0xC0E080;
constexpr uint32_t SPELL_NAME_OFFSET = 0x1E0;

typedef uint32_t(__fastcall *ProcessFn)(uint32_t client, uint32_t edx, uint32_t tick, uint32_t msg);

heallog::SpellMemo g_memo;
volatile uint32_t g_seen, g_hidden;

const char *spellName(uint32_t id) {
    if (id == 0 || id > rd<uint32_t>(SPELL_MAX_ID)) return nullptr;
    const uint32_t rows = rd<uint32_t>(SPELL_ROWS);
    if (!wow::isValidPtr(rows)) return nullptr;
    const uint32_t row = rd<uint32_t>(rows + id * 4);
    if (!wow::isValidPtr(row)) return nullptr;
    uint32_t loc = rd<uint32_t>(LOCALE_INDEX);
    if (loc > 7) loc = 0;
    const uint32_t p = rd<uint32_t>(row + SPELL_NAME_OFFSET + loc * 4);
    return wow::isValidPtr(p) ? (const char *)(uintptr_t)p : nullptr;
}

bool hideSpell(uint32_t id) {
    const uint8_t s = g_memo.get(id);
    if (s != heallog::SpellMemo::UNKNOWN) return s == heallog::SpellMemo::HIDE;
    const bool hide = heallog::hiddenName(spellName(id));
    g_memo.put(id, hide);
    if (hide) LOG("vamp_hide: spell %u (Vampirism) heal log messages dropped", id);
    return hide;
}

// True for a heal log message to drop.
bool dropMessage(uint32_t msg) {
    uint16_t op;
    const uint8_t *body;
    uint32_t n;
    if (!heallog::peek(rd<const uint8_t *>(msg + 4), rd<uint32_t>(msg + 8), rd<uint32_t>(msg + 0x10),
                       rd<uint32_t>(msg + 0x14), &op, &body, &n) ||
        op != SMSG_SPELLHEALLOG)
        return false;
    g_seen++;
    heallog::Heal h;
    if (!heallog::parse(body, n, &h) || !hideSpell(h.spell)) return false;
    g_hidden++;
    return true;
}

struct Site {
    uintptr_t site;
    uintptr_t original; // what the call pointed to (ProcessMessage, or another DLL's redirect)
};
Site g_sites[2] = {{0x537CA0, 0}, {0x603DA6, 0}};

template <int I> uint32_t __fastcall filterDetour(uint32_t client, uint32_t edx, uint32_t tick, uint32_t msg) {
    if (g_sw_heallog.on && msg && dropMessage(msg)) return 1; // what the handlers return; callers check nothing
    return ((ProcessFn)g_sites[I].original)(client, edx, tick, msg);
}
const uintptr_t k_detours[2] = {(uintptr_t)&filterDetour<0>, (uintptr_t)&filterDetour<1>};

int __fastcall luaHide(lua_State L) {
    if (lua::gettop(L) >= 1 && g_sw_heallog.installed) {
        g_sw_heallog.on = lua::argOn(L, 1);
        LOG("vamp_hide: %s (DucielPerf_HideVampirism)", g_sw_heallog.on ? "on" : "off");
    }
    lua::pushnumber(L, g_sw_heallog.on ? 1 : 0);
    lua::pushnumber(L, g_seen);
    lua::pushnumber(L, g_hidden);
    return 3;
}

} // namespace

void registerHealLogLua() {
    if (g_sw_heallog.installed) lua::registerFunction("DucielPerf_HideVampirism", &luaHide);
}

bool setHideVampirism(bool on) {
    if (!g_sw_heallog.installed) return false;
    g_sw_heallog.on = on;
    LOG("vamp_hide: %s (%u heal messages seen, %u dropped so far)", on ? "on" : "off", g_seen, g_hidden);
    return true;
}

bool installHealLog() {
    const int v = config_int("vamp_hide", 0);
    if (v < 0) {
        LOG("vamp_hide: not installed (vamp_hide=-1)");
        return false;
    }
    for (const Site &s : g_sites) {
        if (callsite::check((const uint8_t *)s.site, s.site, PROCESS_MESSAGE, 0) == callsite::UNKNOWN) {
            LOG("vamp_hide: no call at 0x%08X (another DLL?), not installed", (unsigned)s.site);
            return false;
        }
    }
    g_memo.clear();
    for (int i = 0; i < 2; i++) {
        callsite::Result r = callsite::set((uint8_t *)g_sites[i].site, g_sites[i].site, true, PROCESS_MESSAGE,
                                           k_detours[i], &g_sites[i].original,
                                           [](uint8_t *at, const void *b, size_t n) { patch_bytes((uintptr_t)at, b, n); });
        LOG("vamp_hide: call at 0x%08X -> filter (%s)", (unsigned)g_sites[i].site, callsite::resultText(r));
    }
    g_sw_heallog.installed = true;
    g_sw_heallog.on = v > 0;
    LOG("vamp_hide: installed, %s", v > 0 ? "on (Vampirism heal log messages dropped)" : "off (vamp_hide=0)");
    return true;
}

} // namespace perf
