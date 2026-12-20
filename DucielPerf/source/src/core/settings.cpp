// Settings table and Lua API (see settings.h).
#include "settings.h"

#include <string.h>

#include "../modules/allocstats.h"
#include "../modules/crashlog.h"
#include "../modules/floattext.h"
#include "../modules/framestats.h"
#include "../modules/m2animlod.h"
#include "../modules/netlog.h"
#include "../modules/modules.h"
#include "../modules/fxcache.h"
#include "../modules/ossched.h"
#include "../modules/particlefill.h"
#include "../modules/perf.h"
#include "../modules/worldboss.h"
#include "core.h"
#include "infolog.h"
#include "lua.h"
#include "addoncase.h"
#include "nestedaddons.h"

namespace {

// --- Settings window layout -------------------------------------------------------------
// The DucielPerf addon shows a short "simple" view and, with Expert mode on, every setting.
// Each setting is in a group (Setting::section), shown in the order of k_groups; inside a
// group, settings are shown in the order of k_settings:
//   switch group: one checkbox switches every "driven" member at once (bool -> 1/0, a number
//     -> its default (or 1) / 0); the group is on, off or "custom" (some members on). Members
//     that are not driven (MB limits...) are tuning, shown in Expert mode only.
//   list group: a heading over its members, each with its own checkbox.
// Tier: basic = shown in the simple view (for a switch group's members: only in Expert mode,
// under the group's checkbox), expert = Expert mode only, hidden = ducielperf.cfg / slash only.
// A group that is expert-only is not shown at all in the simple view. The window derives the
// groups' states from their members: there is no ducielperf.cfg key for a group.
enum Tier { BASIC, EXPERT, HIDDEN };
enum GroupKind { SWITCH, LIST };

struct Group {
    const char *id, *page, *label, *help;
    GroupKind kind;
    bool expert_only;
};

constexpr Group k_groups[] = {
    // --- Performance page
    {"loading", "perf", "Faster loading",
     "Login, /reload and loading screens: faster game file reads and decompression, compiled addon files kept, "
     "fewer loading screen redraws and pauses, buffered SavedVariables, no Lua garbage collection while addons "
     "load.",
     SWITCH, false},
    {"addons", "perf", "Faster addons",
     "Less CPU for every addon's Lua code: faster string functions, string building without garbage, cached "
     "frame methods, faster Lua memory frees.",
     SWITCH, false},
    {"interface", "perf", "Smoother interface",
     "Less CPU and fewer draw calls for the interface: fast frame raising, fast layout queue, merged UI draw "
     "calls, and hidden built-in unit frames (replaced by your UI) stop receiving unit events.",
     SWITCH, false},
    {"raids", "perf", "Raids and big pulls",
     "Repeated group, aura, health, power and bag updates of the same frame reach addons at most twice; other "
     "players' gear changes no longer refresh your inventory; Lua garbage collection waits for the end of combat.",
     SWITCH, false},
    {"view", "perf", "Long view distance",
     "Only the map chunks in view are updated every frame, and distant or off-screen models are animated less "
     "often. Saves the most with a long far clip.",
     SWITCH, false},
    {"windows", "perf", "Windows scheduling",
     "The game's main thread stays on performance cores, Windows never power-throttles it, and its timers wake "
     "up on time. Applies at the next start.",
     SWITCH, false},
    {"experimental", "perf", "Experimental",
     "Off by default: no gain measured in a raid so far. Turn them on one at a time and compare.", LIST, true},
    {"legacy", "perf", "Older world options",
     "Replaced by \"Update only the map chunks in view\" (Long view distance) and kept for comparison.", LIST,
     true},
    // --- Features page
    {"fixes", "features", "Game bug fixes",
     "Fixes for crashes, freezes, leaks and interface bugs of the game itself: exit errors, text freezes, large "
     "textures, the transmog stutter, the weak-table leak, the chat fade and key label bugs, a larger text cache.",
     SWITCH, false},
    {"features", "features", "Features", "", LIST, false},
    {"combattext", "features", "Damage numbers", "", LIST, false},
    {"reports", "features", "Bug reports", "", LIST, false},
    // --- Diagnostics page (Expert mode)
    {"diag", "diag", "Diagnostics",
     "These help find the cause of low FPS and freezes (PerfLog uses them). They cost a little time, so leave "
     "them off when you don't need them.",
     LIST, true},
    {"ui", "ui", "Addon", "", LIST, true},
};
constexpr int NG = sizeof k_groups / sizeof k_groups[0];

struct Setting {
    const char *key;
    const char *section; // k_groups id: where the settings window shows it (its page: the group's)
    const char *label, *help;
    bool is_bool;
    int def, min, max;
    int module;             // ModuleId that must be loaded (-1: none)
    int (*get)();           // running value
    bool (*set)(int);       // apply live; returns false when it needs a restart. nullptr: restart only
    int (*installed)();     // nullptr, or: its code was installed at startup
    Tier tier;
    bool driven;            // switched by its group's checkbox (switch groups)
};

// --- Getters / setters -------------------------------------------------------------------

template <perf::Switch &S> int swGet() { return S.active(); }
template <perf::Switch &S> int swInstalled() { return S.installed; }
template <perf::Switch &S> bool swSet(int v) {
    if (!S.installed) return v == 0; // off already; on needs a restart
    S.on = v != 0;
    return true;
}

template <int M> int moduleActive() { return g_module_active[M]; }

bool luavmSet(int v) { return perf::setLuaVm(v != 0); }   // detours put in / taken out (1.0)
bool luahgetSet(int v) { return perf::setLuaHGet(v != 0); }
bool loadsleepSet(int v) { return perf::setLoadSleep(v != 0); }
int loadsleepGet() { return perf::loadSleepOn(); }
int loadsleepInstalled() { return perf::loadSleepInstalled(); }
bool layoutqueueSet(int v) { return perf::setLayoutQueue(v != 0); }
bool uimergeSet(int v) { return perf::setUiMerge(v != 0); }
bool visibleItemSet(int v) { return perf::setVisibleItemSkipUi(v != 0); }
bool hideVampSet(int v) { return perf::setHideVampirism(v != 0); }
template <int C> int coalesceGet() { return perf::eventCoalesceGet(C); }
template <int C> bool coalesceSet(int v) { return perf::eventCoalesceSet(C, v != 0); }
int rosterGet() { return perf::rosterCoalesceOn(); }
bool rosterSet(int v) { return perf::setRosterCoalesce(v != 0); }
int wmosortGet() { return perf::wmoSortOn(); }
bool wmosortSet(int v) { return perf::setWmoSort(v != 0); }
int throttleGet() { return perf::chunkThrottleOn(); }
bool throttleSet(int v) { return perf::setChunkThrottle(v != 0); }
int m2lodGet() { return perf::m2AnimLodOn(); }
bool m2lodSet(int v) { return perf::setM2AnimLod(v != 0); }
int cullGet() { return perf::chunkCullOn(); }
bool cullSet(int v) { return perf::setChunkCull(v != 0); }
int cullVerifyGet() { return perf::chunkCullVerifyOn(); }
bool cullVerifySet(int v) { return perf::setChunkCullVerify(v != 0); }
int cullDepthGet() { return perf::chunkCullDepthOn(); }
bool cullDepthSet(int v) { return perf::setChunkCullDepth(v != 0); }
int cull3dGet() { return perf::chunkCull3dOn(); }
bool cull3dSet(int v) { return perf::setChunkCull3d(v != 0); }
int strbufGet() { return perf::strbufInstalled(); }
int exitFixGet() { return fixes::exitFixActive(); }
int hangFixGet() { return fixes::hangFixActive(); }
int texGuardGet() { return fixes::texGuardActive(); }
int glyphCacheGet() { return glyphcache::active(); }
bool methodCacheSet(int v) { return perf::setMethodCache(v != 0); }

int clickGet() { return g_module_active[MOD_CLICKTHROUGH] && clickthrough::g_on; }
bool clickSet(int v) {
    if (!g_module_active[MOD_CLICKTHROUGH]) return v == 0;
    clickthrough::g_on = v != 0;
    return true;
}

int hitboxGet() { return g_module_active[MOD_MODELS] ? models::g_hitbox_circle : 0; }
bool hitboxSet(int v) {
    if (!g_module_active[MOD_MODELS]) return v == 0;
    models::g_hitbox_circle = v;
    return true;
}

int circleFacingGet() { return g_module_active[MOD_MODELS] && models::g_circle_facing; }
bool circleFacingSet(int v) {
    if (!g_module_active[MOD_MODELS]) return v == 0;
    models::setCircleFacing(v != 0);
    return true;
}

int soloMarkersGet() { return g_module_active[MOD_WORLDMARKERS] && worldmarkers::g_solo_markers; }
bool soloMarkersSet(int v) {
    if (!g_module_active[MOD_WORLDMARKERS]) return v == 0;
    worldmarkers::g_solo_markers = v != 0;
    return true;
}

int iconsWallsGet() { return g_module_active[MOD_WORLDMARKERS] && worldmarkers::g_icons_through_walls; }
bool iconsWallsSet(int v) {
    if (!g_module_active[MOD_WORLDMARKERS]) return v == 0;
    worldmarkers::g_icons_through_walls = v != 0;
    return true;
}

int modelCapGet() { return models::addonCap(); }
bool modelCapSet(int v) {
    models::setAddonCap(v);
    return true;
}

int gcdeferGet() { return fstats::gcDeferOn(); }
bool gcdeferSet(int v) {
    fstats::setGcDefer(v != 0);
    return true;
}
int gcloadGet() { return fstats::gcLoadOn(); }
bool gcloadSet(int v) {
    fstats::setGcLoad(v != 0);
    return true;
}
int gcdeferMbGet() { return fstats::gcDeferMb(); }
bool gcdeferMbSet(int v) {
    fstats::setGcDeferMb(v);
    return true;
}
int gcloadMbGet() { return fstats::gcLoadMb(); }
bool gcloadMbSet(int v) {
    fstats::setGcLoadMb(v);
    return true;
}
int ftLifeGet() { return fstats::ftLifeMs(); }
bool ftLifeSet(int v) { return fstats::setFtLifeMs(v); }
int ftCapGet() { return fstats::ftCap(); }
bool ftCapSet(int v) { return fstats::setFtCap(v); }
int ftProjGet() { return fstats::ftProjCache(); }
bool ftProjSet(int v) { return fstats::setFtProjCache(v); }
int ftMergeGet() { return fstats::ftMerge(); }
bool ftMergeSet(int v) { return fstats::setFtMerge(v); }
int infoGet() { return infolog::on(); }
bool infoSet(int v) {
    infolog::setOn(v != 0);
    return true;
}
int infoNamesGet() { return infolog::names(); }
bool infoNamesSet(int v) {
    infolog::setNames(v != 0);
    return true;
}
int infoPcGet() { return infolog::pc(); }
bool infoPcSet(int v) {
    infolog::setPc(v != 0);
    return true;
}
int netlogGet() { return netlog::on(); }
bool netlogSet(int v) { return netlog::setOn(v); }
int netlogInstalled() { return netlog::installed(); }
int crashlogGet() { return crashlog::on(); }
bool crashlogSet(int v) { return crashlog::setOn(v); }
int crashlogInstalled() { return crashlog::installed(); }
int ftMergeHealsGet() { return fstats::ftMergeHeals(); }
bool ftMergeHealsSet(int v) { return fstats::setFtMergeHeals(v != 0); }
int wrCountersGet() { return fstats::wrCounters(); }
bool wrCountersSet(int v) { return fstats::setWrCounters(v != 0); }
int wrDeepGet() { return fstats::wrDeep(); }
bool wrDeepSet(int v) { return fstats::setWrDeep(v != 0); }
int wrM2Get() { return fstats::wrM2(); }
bool wrM2Set(int v) { return fstats::setWrM2(v != 0); }
int fxcGet() { return fxcache::mode(); }
bool fxcSet(int v) { return fxcache::setMode(v); }
int pfillGet() { return particlefill::mode(); }
bool pfillSet(int v) { return particlefill::setMode(v); }
int countingGet() { return fstats::countingOn(); }
bool countingSet(int v) { return fstats::setCountingOn(v != 0); }
int watchdogGet() { return fstats::wd::enabled(); }
bool watchdogSet(int v) { return fstats::wd::setEnabled(v != 0, fstats::wd::threshold()); }
int watchdogMsGet() { return (int)fstats::wd::threshold(); }
bool watchdogMsSet(int v) { return fstats::wd::setEnabled(fstats::wd::enabled(), (uint32_t)v); }
int allocStatsGet() { return allocstats::isOn(); }
bool allocStatsSet(int v) { return allocstats::setOn(v != 0); }
int allocGet() { return alloctrack::isOn(); }
bool allocSet(int v) { return alloctrack::setOn(v != 0); }
int nestedGet() { return nested::wanted(); }
bool nestedSet(int v) { return nested::setWanted(v != 0); }
int addonCaseGet() { return addoncase::wanted(); }
bool addonCaseSet(int v) { return addoncase::setWanted(v != 0); }
int worldBossGet() { return worldboss::on(); }
bool worldBossSet(int v) { return worldboss::setOn(v != 0); }

// Settings used only by the addon (stored here so they live in ducielperf.cfg).
int g_minimap = 1, g_minimap_angle = 225;
int minimapGet() { return g_minimap; }
bool minimapSet(int v) {
    g_minimap = v != 0;
    return true;
}
// hiddenunitevents: applied by the DucielPerf addon (Lua), which reads it every second.
int g_hidden_unit_events = 1;
int hiddenUnitEventsGet() { return g_hidden_unit_events; }
bool hiddenUnitEventsSet(int v) {
    g_hidden_unit_events = v != 0;
    return true;
}
// 0.9.43: default UI fixes, applied by the DucielPerf addon (Lua) on each call.
int g_uifixes = 1;
int uiFixesGet() { return g_uifixes; }
bool uiFixesSet(int v) {
    g_uifixes = v != 0;
    return true;
}
// 1.2: Escape keeps resurrections and summons, applied by the DucielPerf addon (Lua) on each Escape.
int g_esc_requests = 1;
int escRequestsGet() { return g_esc_requests; }
bool escRequestsSet(int v) {
    g_esc_requests = v != 0;
    return true;
}
// 1.0: queued instance reset and the PvP entry of the player menu, applied by the DucielPerf addon (Lua).
int g_reset_queue = 1, g_pvp_menu = 1;
int resetQueueGet() { return g_reset_queue; }
bool resetQueueSet(int v) {
    g_reset_queue = v != 0;
    return true;
}
int pvpMenuGet() { return g_pvp_menu; }
bool pvpMenuSet(int v) {
    g_pvp_menu = v != 0;
    return true;
}
// 0.9.20: /dperf wr / ft reports in the chat (1) or in Logs\ducielperf_reports.log (0).
int g_report_chat = 0;
int reportChatGet() { return g_report_chat; }
bool reportChatSet(int v) {
    g_report_chat = v != 0;
    return true;
}

// pfui_ab (docs/archive/pfui-p28-note.md): a switch for pfUI's DucielPerf changes (bits, read by pfUI with DucielPerf_GetSetting).
// Nothing in the DLL reads it: it exists so the benchmark's A/B line can switch pfUI live.
int g_pfui_ab = 31;
int pfuiAbGet() { return g_pfui_ab; }
bool pfuiAbSet(int v) {
    g_pfui_ab = v;
    return true;
}
// 1.0: the settings window's Expert mode (every setting, one by one).
int g_expert = 0;
int expertGet() { return g_expert; }
bool expertSet(int v) {
    g_expert = v != 0;
    return true;
}
int angleGet() { return g_minimap_angle; }
bool angleSet(int v) {
    g_minimap_angle = v;
    return true;
}

using perf::g_sw_filecache;
using perf::g_sw_framelevel;
using perf::g_sw_loadsleep;
using perf::g_sw_loadwait;
using perf::g_sw_layoutqueue;
using perf::g_sw_uimerge;
using perf::g_sw_visibleitem;
using perf::g_sw_ptrcheck;
using perf::g_sw_heallog;
using perf::g_sw_methodcache;
using perf::g_sw_inflate;
using perf::g_sw_strings;
using perf::g_sw_strlit;
using perf::g_sw_weakfix;
using perf::g_sw_allocidx;
using perf::g_sw_luavm;
using perf::g_sw_luahget;
using perf::g_sw_svwrite;
using perf::g_sw_walkskip;
using perf::g_sw_loadbar;
using perf::g_sw_luacache;
using perf::g_sw_scripttime;

constexpr Setting k_settings[] = {
    // --- loading: Faster loading (page perf)
    {"inflate", "loading", "Faster MPQ decompression",
     "libdeflate instead of the client's zlib for game data (loading screens, zone changes).", true, 1, 0, 1,
     MOD_PERF, &swGet<g_sw_inflate>, &swSet<g_sw_inflate>, &swInstalled<g_sw_inflate>, BASIC, true},
    {"filecache", "loading", "MPQ file-lookup cache", "Remembers where each game file is found in the MPQ archives.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_filecache>, &swSet<g_sw_filecache>, &swInstalled<g_sw_filecache>, BASIC, true},
    {"walkskip", "loading", "Skip non-game folders in the file walk",
     "At the login screen and every UI load the game checks every file in its folder (about 0.4 s for 20,000 "
     "files). Folders it never reads from are left out: any folder starting with '.' (.git inside addons...) and, "
     "in the game folder, folders starting with '_' and Screenshots, Logs, Errors, Documentation. "
     "Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_walkskip>, &swSet<g_sw_walkskip>, &swInstalled<g_sw_walkskip>, BASIC, true},
    {"loadbar", "loading", "Fewer loading screen redraws",
     "While the UI loads, the game redraws the loading screen after every addon file and waits for the screen "
     "refresh each time (13-19 ms per file with vsync: seconds with many addons). It is now redrawn at most every "
     "50 ms; the bar still moves. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_loadbar>, &swSet<g_sw_loadbar>, &swInstalled<g_sw_loadbar>, BASIC, true},
    {"loadsleep", "loading", "Faster loading screens",
     "Removes two 1 ms pauses from loading screens (zone changes, instances): the game's file loader no longer "
     "pauses after every file it loads, and the loading screen checks again at once whether loading is done "
     "instead of pausing between checks. A 140 MB zone load: 2.3-4.5 s -> about 1 s.",
     true, 1, 0, 1, MOD_PERF, &loadsleepGet, &loadsleepSet, &loadsleepInstalled, BASIC, true},
    {"luacache", "loading", "Compiled Lua cache",
     "Big addon files (32 KB or more, such as pfQuest's databases) are compiled once and kept compiled in "
     "_ducielperf_cache; later logins and /reload load them about 30 times faster. A file is kept only after "
     "loading it back gave the same code; changed files are compiled again. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_luacache>, &swSet<g_sw_luacache>, &swInstalled<g_sw_luacache>, BASIC, true},
    {"svwrite", "loading", "Buffered SavedVariables saving",
     "Logout and /reload write SavedVariables in large chunks instead of one system call per value.", true, 1, 0,
     1, MOD_PERF, &swGet<g_sw_svwrite>, &swSet<g_sw_svwrite>, &swInstalled<g_sw_svwrite>, BASIC, true},
    {"gcload", "loading", "Postpone garbage collection while loading",
     "Skips Lua collections while addons and SavedVariables load (login, /reload); collects once when loading "
     "ends. Always off while weirdperformance.dll is loaded (its own garbage collector conflicts).",
     true, 1, 0, 1, MOD_FRAMESTATS, &gcloadGet, &gcloadSet, nullptr, BASIC, true},
    {"gcload_mb", "loading", "Loading GC limit (MB)",
     "Most extra Lua memory allowed while loading before collecting anyway (64-1024).", false, 384, 64, 1024,
     MOD_FRAMESTATS, &gcloadMbGet, &gcloadMbSet, nullptr, EXPERT, false},

    // --- addons: Faster addons (page perf)
    {"luastrings", "addons", "Lua string speedups",
     "Faster %a %d %s classes, a no-match shortcut for string.find/gsub/gfind and faster string interning.", true,
     1, 0, 1, MOD_PERF, &swGet<g_sw_strings>, &swSet<g_sw_strings>, &swInstalled<g_sw_strings>, BASIC, true},
    {"strlit", "addons", "Fast plain-text gsub",
     "string.gsub and string.gfind with a pattern that has no special character (gsub(s, \",\", \"\")...) "
     "search the text directly instead of running the pattern matcher at every position. Same results. Needs "
     "the Lua string speedups. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_strlit>, &swSet<g_sw_strlit>, &swInstalled<g_sw_strlit>, BASIC, true},
    {"strbuf", "addons", "Garbage-free string building",
     "table.concat, string.rep, gsub, format... build their result without temporary strings. Applies at the "
     "next start.",
     true, 1, 0, 1, MOD_PERF, &strbufGet, nullptr, &strbufGet, BASIC, true},
    {"methodcache", "addons", "Fast frame method lookup",
     "frame:Show(), bar:SetValue()... find their method once per frame type and name instead of searching the "
     "frame's class tables on every call: less CPU with nameplate and unit-frame addons. Check mode (the game's "
     "search also runs and any difference is logged): /dperf methodcheck. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_methodcache>, &methodCacheSet, &swInstalled<g_sw_methodcache>, BASIC, true},
    {"allocidx", "addons", "Fast Lua memory frees",
     "To free or resize a block, the game's Lua allocator looks for the 128 KB chunk that owns it by checking "
     "every chunk one by one (1,000-2,500 chunks with a big UI). An index finds it at once: faster garbage "
     "collections (their sweep frees every dead object this way) and table growth. Default on. "
     "Live.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_allocidx>, &swSet<g_sw_allocidx>, &swInstalled<g_sw_allocidx>, BASIC, true},

    // --- interface: Smoother interface (page perf)
    {"framelevel", "interface", "Fast frame raising",
     "One-pass frame-level compaction: no freeze when opening panels, popups or the breath timer.", true, 1, 0, 1,
     MOD_PERF, &swGet<g_sw_framelevel>, &swSet<g_sw_framelevel>, &swInstalled<g_sw_framelevel>, BASIC, true},
    {"layoutqueue", "interface", "Fast UI layout queue",
     "Frames that move or resize are queued for layout without scanning every waiting frame: less CPU per frame "
     "with nameplate and unit-frame addons (100 nameplates: 46-49 -> 60 FPS). Same layout as the game's code.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_layoutqueue>, &layoutqueueSet, &swInstalled<g_sw_layoutqueue>, BASIC, true},
    {"uimerge", "interface", "Merge UI draw calls",
     "Textured UI regions that follow each other in a draw batch with the same texture and blend mode are drawn "
     "with one draw call instead of one each, in the same order: fewer draw calls with pfUI and nameplate addons. "
     "Default on. Live; uimerge=-1 in ducielperf.cfg leaves the game's code alone.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_uimerge>, &uimergeSet, &swInstalled<g_sw_uimerge>, BASIC, true},
    {"hiddenunitevents", "interface", "Mute hidden unit frames",
     "Built-in unit frames hidden by your UI (Turtle raid frames, Blizzard player/target/party bars replaced by "
     "pfUI) stop receiving health events until they are shown again: thousands fewer Lua calls per frame in big "
     "pulls. Visible frames are never touched.",
     true, 1, 0, 1, -1, &hiddenUnitEventsGet, &hiddenUnitEventsSet, nullptr, BASIC, true},

    // --- raids: Raids and big pulls (page perf)
    {"rostercoalesce", "raids", "Merge repeated group updates",
     "When the server sends many group updates in one frame (big multibox pulls), PARTY_MEMBERS_CHANGED, "
     "RAID_ROSTER_UPDATE, PARTY_LEADER_CHANGED and PARTY_LOOT_METHOD_CHANGED reach addons once at once and once "
     "more at the end of the frame, instead of up to 80 times each. Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &rosterGet, &rosterSet, nullptr, BASIC, true},
    {"coalesce_aura", "raids", "Merge repeated aura updates",
     "UNIT_AURA for the same unit token is sent to addons once at once and once more at the end of the frame, "
     "instead of every time the server updates an aura of that unit in the same frame (raid buffs, big pulls). "
     "Handlers read the auras as they are at the end of the frame. Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &coalesceGet<0>, &coalesceSet<0>, nullptr, BASIC, true},
    {"coalesce_health", "raids", "Merge repeated health updates",
     "UNIT_HEALTH for the same unit token: at most once at once and once more at the end of the frame (AoE "
     "damage and heals on a raid). Bars show the health at the end of the frame, as before. Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &coalesceGet<1>, &coalesceSet<1>, nullptr, BASIC, true},
    {"coalesce_power", "raids", "Merge repeated mana, rage, energy updates",
     "UNIT_MANA, UNIT_RAGE, UNIT_ENERGY and UNIT_FOCUS for the same unit token: at most once at once and once "
     "more at the end of the frame. Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &coalesceGet<2>, &coalesceSet<2>, nullptr, BASIC, true},
    {"coalesce_bags", "raids", "Merge repeated bag updates",
     "BAG_UPDATE for the same bag: at most once at once and once more at the end of the frame (looting, "
     "vendoring, stacking, a gear swap). Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &coalesceGet<3>, &coalesceSet<3>, nullptr, BASIC, true},
    {"visibleitem_skipui", "raids", "Other players' gear changes without your inventory refresh",
     "When another player changes gear (a gear set swap, a transmog), the game recomputes your own inventory "
     "state for every slot that changed: 20-25 ms for a 6-slot swap in a raid. This skips that recompute for "
     "other players only; their models, weapons and textures update as before. Default on. "
     "Live; visibleitem_skipui=-1 in ducielperf.cfg leaves the game's code alone.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_visibleitem>, &visibleItemSet, &swInstalled<g_sw_visibleitem>, BASIC, true},
    {"np_ptrcheck", "raids", "Faster nampower pointer checks",
     "nampower 5 checks two addresses each time an addon or the interface asks a frame's name, and Windows walks "
     "a whole block of memory for each check: up to a third of the long frames where many units or gear slots "
     "update at once. The same check is now made on one memory page, every time, nothing remembered. Only with "
     "nampower 5.0.2. Default on. Live; np_ptrcheck=-1 in ducielperf.cfg leaves nampower alone.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_ptrcheck>, &swSet<g_sw_ptrcheck>, &swInstalled<g_sw_ptrcheck>, BASIC, true},
    {"gcdefer", "raids", "Postpone garbage collection in combat",
     "Skips the 100+ ms Lua collections while you are in combat; collects when combat ends. Always off while "
     "weirdperformance.dll is loaded (its own garbage collector conflicts).",
     true, 1, 0, 1,
     MOD_FRAMESTATS, &gcdeferGet, &gcdeferSet, nullptr, BASIC, true},
    {"gcdefer_mb", "raids", "Combat GC limit (MB)",
     "Most extra Lua memory allowed per fight before collecting anyway (8-512). Whatever this says, a "
     "collection runs once the Lua heap reaches 400 MB (the game stops at 500 MB).", false, 128, 8, 512,
     MOD_FRAMESTATS, &gcdeferMbGet, &gcdeferMbSet, nullptr, EXPERT, false},

    // --- view: Long view distance (page perf)
    {"chunkcull", "view", "Update only the map chunks in view",
     "With a long view distance the game updates every map chunk of the square around you each frame, also behind "
     "you. This updates the chunks in view every frame and the others (their memory timers) one frame in eight; "
     "map tiles wholly out of view are not visited in between. Buildings are sorted once per frame. Aims at a far "
     "clip of 2000+ for about the map update cost of 1000. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &cullGet, &cullSet, nullptr, BASIC, true},
    {"chunkcull_depth", "view", "Map chunk cull: stop at the last depth slot",
     "Part of chunkcull: the game sorts what it draws into 32 depth slots along the camera's horizontal direction, "
     "the last ending about 1,067 yards ahead; chunks and objects past that line are not updated for drawing "
     "either. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &cullDepthGet, &cullDepthSet, nullptr, EXPERT, true},
    {"chunkcull_3d", "view", "Map chunk cull: use the camera's height too",
     "Part of chunkcull: chunks in front of you but wholly above or below the view (a camera looking down sees "
     "only the ground near you) are not updated for drawing; their buildings and trees still are when they reach "
     "into the view. With the check on, this runs as a dry run compared against what the game draws. Default on. "
     "Live.",
     true, 1, 0, 1, MOD_PERF, &cull3dGet, &cull3dSet, nullptr, EXPERT, true},
    {"m2animlod", "view", "Animate distant and off-screen models less often",
     "Models (players, creatures, doodads) outside the view or farther than 40 / 80 yards get their bones every "
     "8th / 2nd / 4th frame instead of every frame, kept in place between those frames. Never your character, "
     "your target, your pet or your party. Tuning keys m2animlod_* in ducielperf.cfg. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &m2lodGet, &m2lodSet, nullptr, BASIC, true},

    // --- windows: Windows scheduling (page perf)
    {"os_pcores", "windows", "Main thread on performance cores",
     "On hybrid CPUs (Intel 12th gen and later) the game's main thread is kept on the performance cores (CPU "
     "sets), so Windows never moves it to an efficiency core. Nothing changes on other CPUs. Default on. Applies at the next start.",
     true, 1, 0, 1, -1, &ossched::keyPcores, nullptr, nullptr, BASIC, true},
    {"os_nothrottle", "windows", "No power throttling (EcoQoS)",
     "Windows never slows the game down as a background or battery-saving app (EcoQoS), for the process and the "
     "main thread. With VanillaFixes the process part is already done by it; the main thread part is added. "
     "Default on. Applies at the next start.",
     true, 1, 0, 1, -1, &ossched::keyNothrottle, nullptr, nullptr, BASIC, true},
    {"os_timer", "windows", "1 ms timer resolution",
     "timeBeginPeriod(1): the game's Sleep calls (frame limiter, file loader) wake up on time. 1 = only without "
     "VanillaFixes (it already asks for 0.5 ms), 2 = always, 0 = off. Default 1. Applies at the "
     "next start.",
     false, 1, 0, 2, -1, &ossched::keyTimer, nullptr, nullptr, BASIC, true},
    {"os_wsmin_mb", "windows", "Memory kept in RAM (MB)",
     "Asks Windows to keep at least this much of the game's memory in RAM instead of trimming it when the game is "
     "in the background (soft limit; 0 = off, up to 2048). Default 0. Applies at the next start.",
     false, 0, 0, 2048, -1, &ossched::keyWsmin, nullptr, nullptr, EXPERT, false},

    // --- experimental: Experimental (page perf)
    {"luavm", "experimental", "Faster Lua interpreter (test)",
     "The game's Lua interpreter (luaV_execute) rebuilt from its own code with a modern compiler: the same "
     "results, taint and errors, faster dispatch, values kept in registers, table lookups and number "
     "comparisons inline. Everything else (metamethods, function calls, garbage collection, other DLLs' hooks) "
     "is the game's code. Off by default: faster in /dperf luavm bench, but a 40-man raid replay ran 8.7% "
     "slower with luavm and luahget on (benchmark night of 8-9 Dec). Live; luavm=-1 in ducielperf.cfg leaves the game's code alone.",
     true, 0, 0, 1, MOD_PERF, &swGet<g_sw_luavm>, &luavmSet, &swInstalled<g_sw_luavm>, EXPERT, false},
    {"luahget", "experimental", "Faster Lua table lookups (test)",
     "The game's table lookups (luaH_get, luaH_getstr, luaH_getnum) rebuilt the same way, for everything that "
     "is not the interpreter (the C API, the game's own gettable / settable). Keys that are tables or frames "
     "(t[frame]) no longer cost a function call per entry checked. Off by default. Live; luahget=-1 in "
     "ducielperf.cfg leaves the game's code alone.",
     true, 0, 0, 1, MOD_PERF, &swGet<g_sw_luahget>, &luahgetSet, &swInstalled<g_sw_luahget>, EXPERT, false},
    {"shadow_particlefill", "experimental", "Faster particle vertices (testing)",
     "The game's particle vertex builder (fire, spells, smoke: every particle every frame) replaced by a "
     "rewrite that writes the same bytes, about twice as fast. 0 off, 1 on, 2 check (the game's code runs and "
     "every 64th call both run and are compared; differences in Logs\\ducielperf_diff.log). Default off: no difference "
     "measured in a 40-man raid replay (5 Dec). Live.",
     false, 0, 0, 2, -1, &pfillGet, &pfillSet, nullptr, EXPERT, false},
    {"fxcache", "experimental", "Reuse spell ground effect geometry (testing)",
     "Spell effects drawn on the ground under a model ask the world for the triangles under them every frame. "
     "This answers from a copy of the last answer for the same spot (at most fxcache_ms old, 250 by default; "
     "dropped when a map object moves or loads). 0 off, 1 on, 2 check (the world is asked anyway and the copy "
     "compared; counts in Logs\\ducielperf.log). Default off: no difference measured in a 40-man raid "
     "replay (5 Dec). Live.",
     false, 0, 0, 2, -1, &fxcGet, &fxcSet, nullptr, EXPERT, false},
    {"os_mmcss", "experimental", "MMCSS \"Games\" priority",
     "Registers the main thread with the Windows multimedia scheduler as a game, which raises its scheduling "
     "priority while it runs. Default off: test it first. Applies at the next start.",
     true, 0, 0, 1, -1, &ossched::keyMmcss, nullptr, nullptr, EXPERT, false},

    // --- legacy: Older world options (page perf)
    {"wmosort", "legacy", "Sort city buildings once per frame",
     "Each frame the game puts every building (WMO) into its depth slot once for every map chunk that references "
     "it: hundreds of times for a big city building. This keeps only the last placement of each, with the same "
     "result. Saves the most in cities with a long view distance. Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &wmosortGet, &wmosortSet, nullptr, EXPERT, false},
    {"chunkthrottle", "legacy", "Update far map chunks less often",
     "Map chunks outside the camera's view box (behind you or beyond the sides) are updated one frame out of four "
     "instead of every frame; chunks near the view are updated every frame as before. Saves time with a long view "
     "distance (far clip). Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &throttleGet, &throttleSet, nullptr, EXPERT, false},

    // --- fixes: Game bug fixes (page features)
    {"exitfix", "fixes", "Exit error fix",
     "Prevents two errors when the game closes: \"Memory Invalid Block, SGroupPtr\" and an access violation at 0x76710E (UI layout queue cleanup). Applies at the next start.",
     true, 1, 0, 1, -1, &exitFixGet, nullptr, &exitFixGet, BASIC, true},
    {"hangfix", "fixes", "Text freeze fixes",
     "Fixes two game freezes caused by text: a text containing \"|01\" or \"|02\" put on a text element "
     "(SetText, e.g. by an addon), and the cursor moving past a colour code at the end of an edit box. Default on. Applies at the next start.",
     true, 1, 0, 1, -1, &hangFixGet, nullptr, &hangFixGet, BASIC, true},
    {"texguard", "fixes", "Large texture crash fix",
     "The game decodes every texture into one buffer sized for 512x512. A larger texture (from an addon, or a "
     "patch) was written past its end and crashed the game (access violation at 0x4492E5 or 0x5A87F1). Such a "
     "texture is now decoded in a buffer of its own. Default on. Applies at the next start.",
     true, 1, 0, 1, -1, &texGuardGet, nullptr, &texGuardGet, BASIC, true},
    {"transmogfix", "fixes", "Transmog fix",
     "Removes the frame drops caused by the server's transmog durability updates. Applies at the next start.",
     true, 1, 0, 1, -1, &moduleActive<MOD_TRANSMOGFIX>, nullptr, &moduleActive<MOD_TRANSMOGFIX>, BASIC, true},
    {"weakfix", "fixes", "Lua weak-table leak fix",
     "The game's Lua (5.0.2) never frees a table that was ever weak (setmetatable(t, {__mode = ...})): it and "
     "what it holds stay in memory until the game closes, and every garbage collection walks past them again. "
     "This applies Lua 5.0.3's fix. Default on. Live.",
     true, 1, 0, 1, MOD_PERF, &swGet<g_sw_weakfix>, &swSet<g_sw_weakfix>, &swInstalled<g_sw_weakfix>, BASIC, true},
    {"uifixes", "fixes", "Default UI fixes",
     "Fixes two bugs in the game's interface: a chat frame that stops fading in after the mouse leaves and comes "
     "back quickly, and an action button that keeps the old key's label after its key is unbound (stances, self "
     "buffs). Default on. Live.",
     true, 1, 0, 1, -1, &uiFixesGet, &uiFixesSet, nullptr, BASIC, true},
    {"glyphcache", "fixes", "Larger text cache",
     "Each font keeps its rendered letters on textures 4x larger (256x1024 instead of 256x256). In crowds the "
     "game's cache fills up: names over heads jitter sideways, letters go missing now and then, and text is "
     "rebuilt every frame. Up to 512 KB of video memory per texture instead of 128 KB, only for fonts that need "
     "it. Default on. Applies at the next start.",
     true, 1, 0, 1, -1, &glyphCacheGet, nullptr, &glyphCacheGet, BASIC, true},

    // --- features: Features (page features)
    {"worldmarkers", "features", "World markers",
     "Animated ground markers synced to the group (/wm). Applies at the next start.", true, 1, 0, 1, -1,
     &moduleActive<MOD_WORLDMARKERS>, nullptr, &moduleActive<MOD_WORLDMARKERS>, BASIC, false},
    {"solo_markers", "features", "Markers when not in a group",
     "Outside a group you can place world markers (/wm) and raid target icons (skull, cross...). The icons are "
     "seen by you alone: the server only shares them inside a group, and joining one replaces them with the "
     "group's. In a group nothing changes: leader or assist as usual. Default on. Live.",
     true, 1, 0, 1, MOD_WORLDMARKERS, &soloMarkersGet, &soloMarkersSet, nullptr, BASIC, false},
    {"raid_icons_walls", "features", "Raid target icons through walls",
     "Off (default): the skull, cross... over a marked unit are hidden while it is out of sight (behind a wall, "
     "a building or a hill) and come back when you see it again. On: shown through everything, as the game "
     "draws them. /dperf raidicons switches it. New in 0.9.62. Live.",
     true, 0, 0, 1, MOD_WORLDMARKERS, &iconsWallsGet, &iconsWallsSet, nullptr, BASIC, false},
    {"interact", "features", "Interact and loot keys",
     "Key bindings to interact with the nearest NPC/object and to loot all nearby corpses. Applies at the next "
     "start.",
     true, 1, 0, 1, -1, &moduleActive<MOD_INTERACT>, nullptr, &moduleActive<MOD_INTERACT>, BASIC, false},
    {"clickthrough", "features", "Smart mouse targeting",
     "Clicks pick lootable corpses first, then objects, then NPCs. Off in battlegrounds.", true, 1, 0, 1, -1,
     &clickGet, &clickSet, &moduleActive<MOD_CLICKTHROUGH>, BASIC, false},
    {"models", "features", "World models for addons",
     "Lets addons place 3D models and ground rings in the world (DP_SpawnModel, DP_AttachModel, "
     "DP_RingModelPath...), e.g. the DucielAggro aggro rings. Applies at the next start.",
     true, 1, 0, 1, -1, &moduleActive<MOD_MODELS>, nullptr, &moduleActive<MOD_MODELS>, BASIC, false},
    {"hitbox_circle", "features", "Target circle = hitbox",
     "Sizes the circle under your target to its hitbox. 1 = combat reach (what melee range uses, default), "
     "2 = bounding radius (body size), 0 = the game's circle (model size).",
     false, 1, 0, 2, MOD_MODELS, &hitboxGet, &hitboxSet, nullptr, BASIC, false},
    {"circle_facing", "features", "Target circle shows the facing",
     "The circle under your target points where it looks: a tip in front, the circle fading behind. Same colours, "
     "glow and size as the game's circle. Off: the game's circle, turned to the camera.",
     true, 1, 0, 1, MOD_MODELS, &circleFacingGet, &circleFacingSet, nullptr, BASIC, false},
    {"models_addon_cap", "features", "World models: most one addon may hold (%)",
     "Every addon shares one pool of 512 world models (boss area drawings, aggro rings, world markers...). No "
     "single addon may hold more than this percent of it, so a runaway one (rings on every mob of a big pack) "
     "can't stop the others from drawing. A refused spawn is logged in Logs\\ducielperf.log. 0 = no cap. Default "
     "50. Live.",
     false, 50, 0, 100, MOD_MODELS, &modelCapGet, &modelCapSet, nullptr, EXPERT, false},
    {"replay", "features", "World replays (DucielReplay)",
     "Records the world as the server sends it and replays it later (/replay): watch a fight again, or benchmark "
     "the same fight run after run. Nothing is recorded until you ask. Applies at the next start.",
     true, 1, 0, 1, -1, &moduleActive<MOD_REPLAY>, nullptr, &moduleActive<MOD_REPLAY>, BASIC, false},
    {"nestedaddons", "features", "Nested addon folders",
     "Addon packs kept inside their parent addon's folder (BigWigs\\Raids\\MC\\BigWigs_MC.toc) are listed and "
     "loaded like normal addons, without folder links: a file <Addon>_<Name>.toc one or two folders inside a "
     "top-level addon. A real top-level folder of the same name wins. Default on. Applies at the "
     "next login.",
     true, 1, 0, 1, -1, &nestedGet, &nestedSet, nullptr, BASIC, false},
    {"addoncase", "features", "Addon folders with the wrong case",
     "An addon whose folder is not written with the capitals its .toc file has (pfquest instead of pfQuest) gets "
     "the .toc's name in the game: many addons compare their name exactly and don't start, or give errors, "
     "otherwise. No file or folder is renamed; each corrected name is in Logs\\ducielperf.log. Default on. "
     "Applies at the next login.",
     true, 1, 0, 1, -1, &addonCaseGet, &addonCaseSet, nullptr, BASIC, false},
    {"worldboss", "features", "World boss lockouts in Raid Info",
     "The server locks you out of a world boss (Azuregos, Kazzak, the dragons, Dark Reaver, Concavius...) until "
     "the weekly reset, but only says so in the chat (\"You are now locked out of Emeriss until the next weekly "
     "reset.\"). These locks are recorded from that message, per character, and shown in the Raid Info window "
     "(Social, Raid tab) after your raid saves, with the time left. The weekly reset is the server's raid one "
     "(Wednesday 02:00 UTC, or as seen in your 7-day raid saves). Other addons still see only the server's "
     "saves. Default on. Live.",
     true, 1, 0, 1, -1, &worldBossGet, &worldBossSet, nullptr, BASIC, false},
    {"reset_queue", "features", "Queued instance reset",
     "\"Reset all instances\" (your portrait's menu, or /dperf reset) fails while someone of the group is still "
     "inside, offline or zoning in. The reset then stays queued: it is tried again every 5 s and after each group "
     "change, until it works, you are no longer the leader, you enter an instance, you cancel it (the menu entry "
     "again, or /dperf reset cancel) or 10 minutes have passed. The repeated refusals are kept out of the chat. "
     "An offline member: the server refuses while they are in the group, so the offline members are named once and "
     "the reset is tried again only when they come back or leave. Default on. Live.",
     true, 1, 0, 1, -1, &resetQueueGet, &resetQueueSet, nullptr, BASIC, false},
    {"pvp_menu", "features", "PvP toggle in your portrait's menu",
     "Right-clicking your own portrait (player frame, pfUI's too) shows \"Enable PvP\" or \"Disable PvP\", as /pvp. "
     "The text follows the PvP flag you asked for, also in a sanctuary. Turning PvP off keeps you flagged five "
     "more minutes: the entry then reads \"PvP: turning off...\" and clicking it keeps you flagged. Default on. "
     "Live.",
     true, 1, 0, 1, -1, &pvpMenuGet, &pvpMenuSet, nullptr, BASIC, false},
    {"esc_requests", "features", "Escape keeps resurrections and summons",
     "Escape no longer refuses or closes a resurrection or a summon by mistake: the request stays until you click "
     "a button or its time runs out. Escape still does everything else meanwhile (windows, target, cast, game "
     "menu), and still closes the other requests (group, trade, duel...). Default on. Live.",
     true, 1, 0, 1, -1, &escRequestsGet, &escRequestsSet, nullptr, BASIC, false},

    // --- combattext: Damage numbers (page features)
    {"vamp_hide", "combattext", "Hide Vampirism heals",
     "The server sends a heal message for every Vampirism proc (\"X's Vampirism heals X for 2\"): one per hit per "
     "item, for every player nearby, hundreds a second in AoE pulls. Each is a combat log line, an event for every "
     "combat log addon and a heal number. With this on they are dropped: no line, no event, no number (health is "
     "unchanged, and combat log meters no longer count Vampirism healing). Default off. Live; "
     "vamp_hide=-1 in ducielperf.cfg leaves the game's code alone.",
     true, 0, 0, 1, MOD_PERF, &swGet<g_sw_heallog>, &hideVampSet, &swInstalled<g_sw_heallog>, BASIC, false},
    {"ft_life_ms", "combattext", "Damage number lifetime (ms)",
     "How long normal hits and DoT ticks float over mobs: 300-3000 ms, 0 = the game's 1500. Shorter means fewer "
     "numbers on screen at once in big pulls (they rise and fade faster). Crits keep 1500.",
     false, 0, 0, 3000, MOD_FRAMESTATS, &ftLifeGet, &ftLifeSet, nullptr, EXPERT, false},
    {"ft_cap", "combattext", "DoT number limit",
     "New DoT tick numbers are not shown while this many damage numbers are on screen (0 = no limit). Direct "
     "hits, crits and misses are always shown.",
     false, 0, 0, 1000, MOD_FRAMESTATS, &ftCapGet, &ftCapSet, nullptr, EXPERT, false},
    {"ft_merge", "combattext", "Merge damage numbers above",
     "When more than this many hits of one spell land within 0.1 s (Volley, traps, AoE DoT ticks), all of them "
     "(the ones already shown are removed) become one number with the total and the hit count, e.g. \"9620 (102 "
     "hits)\", on your target if it was hit, else on the first mob hit. 1 = any 2+ hits merge. Crits are merged "
     "separately. 0 = off (default).",
     false, 0, 0, 1000, MOD_FRAMESTATS, &ftMergeGet, &ftMergeSet, nullptr, EXPERT, false},
    {"ft_mergeheals", "combattext", "Merge heal numbers too",
     "With damage number merging on, SuperWoW's green heal numbers are merged the same way: heals landing within "
     "0.1 s (direct heals, HoTs and vampirism, which cannot be told apart) become one number with the total and "
     "the hit count. Crits are merged separately. Default on. Live.",
     true, 1, 0, 1, MOD_FRAMESTATS, &ftMergeHealsGet, &ftMergeHealsSet, nullptr, EXPERT, false},
    {"ft_projcache", "combattext", "Faster damage number placement",
     "1 = place the damage numbers on screen with a faster copy of the game's own search (same positions, less "
     "time per frame with many numbers). 2 = check mode: runs both, keeps the game's result and logs any "
     "difference. 0 = the game's code (default).",
     false, 0, 0, 2, MOD_FRAMESTATS, &ftProjGet, &ftProjSet, nullptr, EXPERT, false},

    // --- reports: Bug reports (page features)
    {"infolog", "reports", "Session info log",
     "Writes Logs\\ducielperf_info.log: ducielperf settings, game version and graphics settings, the DLLs loaded "
     "in the game, your addons with their versions, loading screen times, freezes and setting changes. Send it "
     "with your other logs when asking for help (/dperf report). The account name is never written. Default on. Live.",
     true, 1, 0, 1, -1, &infoGet, &infoSet, nullptr, BASIC, false},
    {"info_names", "reports", "Info log: character name and realm",
     "Include your character name and realm in the session info log. Off: only class, level and zone. Live.",
     true, 1, 0, 1, -1, &infoNamesGet, &infoNamesSet, nullptr, BASIC, false},
    {"info_pc", "reports", "Info log: PC details",
     "Include Windows version, CPU, RAM, graphics card and screen in the session info log (written at the next "
     "game start). Live.",
     true, 1, 0, 1, -1, &infoPcGet, &infoPcSet, nullptr, BASIC, false},
    {"netlog", "reports", "Network message journal",
     "Keeps the last 1024 messages the game received from the server and sent to it (time, message, size) in "
     "memory, and writes them to Logs\\ducielperf_net.log when you leave the world (logout, logout by the "
     "server, disconnect), with whether the logout was asked by this game, and in the crash report. "
     "/dperf netlog writes it now. No file is written per message. Needs the replay hooks (replay=1, the "
     "default). Default on. Live.",
     true, 1, 0, 1, MOD_REPLAY, &netlogGet, &netlogSet, &netlogInstalled, EXPERT, false},
    {"crashlog", "reports", "Crash report",
     "When the game crashes, writes Logs\\ducielperf_crash.log before the game's own error report (which still "
     "comes, with its minidump): which DLL the crash is in and where, the registers, the call stack with the "
     "module of each address, the Lua function that was running, the last network messages and the loaded DLLs. "
     "Default on. Live.",
     true, 1, 0, 1, -1, &crashlogGet, &crashlogSet, &crashlogInstalled, EXPERT, false},

    // --- diag: Diagnostics (page diag)
    {"framestats", "diag", "Frame counters",
     "Per-frame time spent in file reads, decompression, models, textures, packets and GC (used by PerfLog).",
     true, 0, 0, 1, MOD_FRAMESTATS, &countingGet, &countingSet, nullptr, EXPERT, false},
    {"wr_counters", "diag", "World render counters",
     "With the frame counters on, times the parts of the 3D scene and of the world update (/dperf wr: terrain, "
     "models, sky, units, camera...). 0 = those calls stay exactly as the game has them. Live.",
     true, 1, 0, 1, MOD_FRAMESTATS, &wrCountersGet, &wrCountersSet, nullptr, EXPERT, false},
    {"wr_deep", "diag", "Per-chunk world counters",
     "With the world render counters on, also times the per-map-chunk calls of the map update (wmChunks, "
     "wmChunkSort, wmChunkWmo, wmChunkLiquid in /dperf wr). They run thousands of times per frame, so the "
     "timing itself adds to wmPass3 and worldRender while on. Default off. Live.",
     true, 0, 0, 1, MOD_FRAMESTATS, &wrDeepGet, &wrDeepSet, nullptr, EXPERT, false},
    {"wr_m2", "diag", "M2 draw counters",
     "With the world render counters on, also splits wrModels (the model draw): per entry type, render "
     "states, buffers, bones, the draw call, and the Direct3D calls it makes, with redundant ones counted "
     "(md* and d3d* in /dperf wr and the replay benchmark). Thousands of timed calls per frame: wrModels "
     "itself grows while on. Default off. Live.",
     true, 0, 0, 1, MOD_FRAMESTATS, &wrM2Get, &wrM2Set, nullptr, EXPERT, false},
    {"report_chat", "diag", "Reports in chat",
     "/dperf wr and /dperf ft print their full report in the chat instead of writing it to "
     "Logs\\ducielperf_reports.log (default off: one summary line in the chat). /dperf wr 5 chat does it once.",
     true, 0, 0, 1, -1, &reportChatGet, &reportChatSet, nullptr, EXPERT, false},
    {"watchdog", "diag", "Freeze watchdog",
     "Samples the game during long frames and writes a report to Logs\\ducielperf_freezes.log.", true, 0, 0, 1,
     MOD_FRAMESTATS, &watchdogGet, &watchdogSet, nullptr, EXPERT, false},
    {"watchdog_ms", "diag", "Watchdog threshold (ms)", "Frames longer than this are reported (100-10000).", false,
     1000, 100, 10000, MOD_FRAMESTATS, &watchdogMsGet, &watchdogMsSet, nullptr, EXPERT, false},
    {"allocstats", "diag", "Allocations in freezes",
     "With the freeze watchdog on, adds to each report in Logs\\ducielperf_freezes.log who allocated memory "
     "during the frame: page commits and releases (VirtualAlloc, heap growth) timed over the whole frame, heap "
     "(malloc, HeapAlloc) and the game's allocator (SMemAlloc) from a third of the threshold on, per module "
     "(WoW.exe, its Lua, each DLL) and per call site, with the session's totals. /dperf allocstats shows the "
     "session; tools/allocstats.py sums a log. Measurement only. Hooks ntdll's allocation functions while on, so "
     "default off. Live.",
     true, 0, 0, 1, MOD_FRAMESTATS, &allocStatsGet, &allocStatsSet, nullptr, EXPERT, false},
    {"alloctrack", "diag", "Allocation tracking",
     "Charges every Lua allocation to the addon that made it (garbage per addon, used by PerfLog).", true, 0, 0,
     1, MOD_ALLOCTRACK, &allocGet, &allocSet, nullptr, EXPERT, false},
    {"scripttime", "diag", "Script handler time",
     "Times every frame script run in play (OnEvent, OnUpdate, OnShow...) and charges it to its function "
     "(file:line) and addon, without wrapping handlers in Lua. Read by PerfLog; the session's slowest functions "
     "go to Logs\\ducielperf.log at the next /reload or login. Needs loadtime. Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &swGet<g_sw_scripttime>, &swSet<g_sw_scripttime>, &swInstalled<g_sw_scripttime>, EXPERT, false},
    {"chunkcull_verify", "diag", "Check the map chunk cull",
     "Measuring aid for chunkcull: each frame, checks that no building reaching the view was left out of its depth "
     "slot, and that the view box is the one the cull reads. Results in /dperf status and the log. Costs some time "
     "while on. Default off. Live.",
     true, 0, 0, 1, MOD_PERF, &cullVerifyGet, &cullVerifySet, nullptr, EXPERT, false},
    {"pfui_ab", "diag", "pfUI changes (A/B)",
     "Bits read by pfUI (Duciel's copy), for A/B benchmarks: 1 animation groups owned by frames, 2 boss frames "
     "built at raid entry, 4 inspect / talent skins at first show, 8 updatenotify on its own frame, 16 unit "
     "frame flush budget. Default 31 (all on). Does nothing in the DLL. Live.",
     false, 31, 0, 31, -1, &pfuiAbGet, &pfuiAbSet, nullptr, HIDDEN, false},

    // --- ui: Addon (page ui)
    {"minimap", "ui", "Minimap button", "Show the DucielPerf minimap button.", true, 1, 0, 1, -1, &minimapGet,
     &minimapSet, nullptr, HIDDEN, false},
    {"minimap_angle", "ui", "Minimap button position", "", false, 225, 0, 359, -1, &angleGet, &angleSet, nullptr, HIDDEN, false},
    {"ui_expert", "ui", "Expert mode", "Show every setting in the settings window, one by one.", true, 0, 0, 1, -1,
     &expertGet, &expertSet, nullptr, HIDDEN, false},
};
constexpr int N = sizeof k_settings / sizeof k_settings[0];



constexpr bool strEq(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}
constexpr int groupOf(const char *id) {
    for (int i = 0; i < NG; i++)
        if (strEq(k_groups[i].id, id)) return i;
    return -1;
}
// Checked when building: keys are unique, every section is a known group, and the
// sections come in the order of k_groups (so k_settings is the window's order).
constexpr bool tableValid() {
    int last = 0;
    for (int i = 0; i < N; i++) {
        for (int j = 0; j < i; j++)
            if (strEq(k_settings[i].key, k_settings[j].key)) return false;
        int g = groupOf(k_settings[i].section);
        if (g < last) return false;
        last = g;
    }
    return true;
}
static_assert(tableValid(), "k_settings: duplicate key, unknown section, or sections out of k_groups order");

const char *pageOf(const Setting &s) { return k_groups[groupOf(s.section)].page; }
bool addonOnly(const Setting &s) { return strEq(pageOf(s), "ui"); } // the DucielPerf addon's own settings

int g_saved[N];   // value in ducielperf.cfg
int g_startup[N]; // value in ducielperf.cfg when the game started

int norm(const Setting &s, int v) { return s.is_bool ? (v != 0) : v; }

int clampValue(const Setting &s, int v) {
    if (s.is_bool) return v != 0;
    return v < s.min ? s.min : v > s.max ? s.max : v;
}

bool available(int i) {
    const Setting &s = k_settings[i];
    if (s.module >= 0 && !g_module_active[s.module]) return false;
    // Wanted at startup but not installed: owned by another DLL or unexpected code.
    if (s.installed && g_startup[i] && !s.installed()) return false;
    return true;
}

bool pending(int i) {
    const Setting &s = k_settings[i];
    return available(i) && norm(s, g_saved[i]) != norm(s, s.get());
}

int find(const char *key) {
    if (!key) return -1;
    for (int i = 0; i < N; i++)
        if (strcmp(k_settings[i].key, key) == 0) return i;
    return -1;
}

int luaArgInt(lua_State L, int i) {
    if (lua::type(L, i) == lua::TBOOLEAN) return lua::toboolean(L, i);
    if (lua::type(L, i) == lua::TNIL) return 0;
    return (int)lua::tonumber(L, i);
}

void pushOpt(lua_State L, bool b) {
    if (b) lua::pushnumber(L, 1);
    else lua::pushnil(L);
}

int __fastcall luaSettingInfo(lua_State L) {
    int i = lua::isnumber(L, 1) ? (int)lua::tonumber(L, 1) - 1 : -1;
    if (i < 0 || i >= N) return 0;
    const Setting &s = k_settings[i];
    lua::pushstring(L, s.key);
    lua::pushstring(L, s.label);
    lua::pushstring(L, pageOf(s));
    pushOpt(L, s.is_bool);
    lua::pushnumber(L, s.get());
    lua::pushnumber(L, g_saved[i]);
    lua::pushnumber(L, s.def);
    lua::pushnumber(L, s.min);
    lua::pushnumber(L, s.max);
    pushOpt(L, s.set != nullptr);
    pushOpt(L, available(i));
    pushOpt(L, pending(i));
    lua::pushstring(L, s.help);
    // The settings window's layout: group id, tier, driven by the group's checkbox, position.
    lua::pushstring(L, s.section);
    lua::pushstring(L, s.tier == BASIC ? "basic" : s.tier == EXPERT ? "expert" : "hidden");
    pushOpt(L, s.driven);
    lua::pushnumber(L, i + 1);
    return 17;
}

// DucielPerf_GroupInfo(i) -> id, page, label, help, kind ("switch" / "list"), expertOnly (1 / nil);
// nothing past the last group. Groups in the order the window shows them.
int __fastcall luaGroupInfo(lua_State L) {
    int i = lua::isnumber(L, 1) ? (int)lua::tonumber(L, 1) - 1 : -1;
    if (i < 0 || i >= NG) return 0;
    const Group &g = k_groups[i];
    lua::pushstring(L, g.id);
    lua::pushstring(L, g.page);
    lua::pushstring(L, g.label);
    lua::pushstring(L, g.help);
    lua::pushstring(L, g.kind == SWITCH ? "switch" : "list");
    pushOpt(L, g.expert_only);
    return 6;
}

int __fastcall luaGetSetting(lua_State L) {
    int i = find(lua::isstring(L, 1) ? lua::tostring(L, 1) : nullptr);
    if (i < 0) return 0;
    lua::pushnumber(L, k_settings[i].get());
    lua::pushnumber(L, g_saved[i]);
    pushOpt(L, pending(i));
    return 3;
}

int __fastcall luaSetSetting(lua_State L) {
    int i = find(lua::isstring(L, 1) ? lua::tostring(L, 1) : nullptr);
    if (i < 0) return 0;
    const Setting &s = k_settings[i];
    int v = clampValue(s, luaArgInt(L, 2));
    bool applied = false;
    if (available(i) && s.set) applied = s.set(v);
    if (v != g_saved[i]) {
        if (config_set_int(s.key, v)) g_saved[i] = v;
        if (!addonOnly(s)) {
            LOG("settings: %s=%d%s", s.key, v, applied ? "" : " (applies at the next start)");
            infolog::event("setting %s=%d%s", s.key, v, applied ? "" : " (applies at the next start)");
        }
    }
    lua::pushnumber(L, s.get());
    pushOpt(L, pending(i));
    return 2;
}

} // namespace

void settings_init() {
    for (int i = 0; i < N; i++) {
        const Setting &s = k_settings[i];
        g_saved[i] = g_startup[i] = clampValue(s, config_int(s.key, s.def));
    }
    g_expert = g_saved[find("ui_expert")];
    // Values with no module install of their own.
    g_minimap = g_saved[find("minimap")];
    g_minimap_angle = g_saved[find("minimap_angle")];
    g_report_chat = g_saved[find("report_chat")];
    g_pfui_ab = g_saved[find("pfui_ab")];
    g_hidden_unit_events = g_saved[find("hiddenunitevents")];
    g_uifixes = g_saved[find("uifixes")];
    g_esc_requests = g_saved[find("esc_requests")];
    g_reset_queue = g_saved[find("reset_queue")];
    g_pvp_menu = g_saved[find("pvp_menu")];
    worldboss::setOn(g_saved[find("worldboss")] != 0);
    // Keep the configured watchdog threshold even while the watchdog is off.
    if (g_module_active[MOD_FRAMESTATS] && !fstats::wd::enabled())
        fstats::wd::setEnabled(false, (uint32_t)g_saved[find("watchdog_ms")]);
    if (g_module_active[MOD_ALLOCTRACK] && g_saved[find("alloctrack")]) alloctrack::setOn(true);
    if (g_module_active[MOD_FRAMESTATS] && g_saved[find("allocstats")]) allocstats::setOn(true); // 1.0.1
    if (g_module_active[MOD_CLICKTHROUGH]) clickthrough::g_on = true;
    if (g_module_active[MOD_MODELS]) models::g_hitbox_circle = g_saved[find("hitbox_circle")];
    if (g_module_active[MOD_MODELS]) models::g_circle_facing = g_saved[find("circle_facing")] != 0;
    if (g_module_active[MOD_MODELS]) models::setAddonCap(g_saved[find("models_addon_cap")]);
    if (g_module_active[MOD_WORLDMARKERS]) worldmarkers::g_solo_markers = g_saved[find("solo_markers")] != 0;
    if (g_module_active[MOD_WORLDMARKERS]) worldmarkers::g_icons_through_walls = g_saved[find("raid_icons_walls")] != 0;
}

void settings_forEach(SettingFn f, void *ctx) {
    for (int i = 0; i < N; i++) {
        const Setting &s = k_settings[i];
        if (addonOnly(s)) continue;
        f(s.key, available(i) ? s.get() : g_saved[i], g_saved[i], available(i), pending(i), ctx);
    }
}

bool settings_applyLive(const char *key, int value, int *was) {
    int i = find(key);
    if (i < 0 || !available(i) || !k_settings[i].set) return false;
    const Setting &s = k_settings[i];
    if (was) *was = s.get();
    int v = clampValue(s, value);
    if (!s.set(v)) return false;
    LOG("settings: %s=%d for now (not saved)", s.key, v);
    return true;
}

void settings_registerLua() {
    lua::registerFunction("DucielPerf_SettingInfo", &luaSettingInfo);
    lua::registerFunction("DucielPerf_GroupInfo", &luaGroupInfo);
    lua::registerFunction("DucielPerf_GetSetting", &luaGetSetting);
    lua::registerFunction("DucielPerf_SetSetting", &luaSetSetting);
}
