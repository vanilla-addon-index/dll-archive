// Game lifecycle hooks: Lua registration, version table, logout, per-frame.
// Port of WeirdUtils src/main.zig (core hooks).
#include "scripts.h"

#include <windows.h>

#include "../modules/allocstats.h"
#include "../modules/framestats.h"
#include "../modules/modules.h"
#include "../modules/ossched.h"
#include "../modules/itemcache.h"
#include "../modules/scanplayers.h"
#include "../modules/netlog.h"
#include "../modules/netrec.h"
#include "../modules/m2animlod.h"
#include "../modules/m2draw.h"
#include "../modules/perf.h"
#include "../modules/worldboss.h"
#include "core.h"
#include "dptracy.h"
#include "game.h"
#include "lua.h"
#include "infolog.h"
#include "addoncase.h"
#include "nestedaddons.h"
#include "settings.h"
#include "shadowcall.h"

// --- Lua protection bypass (0x42A320) -------------------------------------------------
// Before calling a C function, the Lua VM calls this with ECX = function
// pointer to reject functions outside WoW.exe. Make it a no-op so functions
// in this DLL can be called.
typedef void(__fastcall *ProtectionFn)(void *);
static ProtectionFn o_protection;
static void __fastcall protectionDetour(void *) {}

// --- Version table -------------------------------------------------------------------
// Global WeirdUtils = { module = "version", ... } and GetWeirdUtilsVersion(name?).
// Kept for compatibility: AutoMarker enables world markers only when
// GetWeirdUtilsVersion("worldmarkers") is non-nil. Entries are merged into an
// existing table if another DLL created one.

struct ModuleVersion {
    int module; // -1 = always listed
    const char *name;
    const char *version;
};

static const ModuleVersion k_versions[] = {
    {-1, "ducielperf", DP_VERSION},
    {MOD_WORLDMARKERS, "worldmarkers", "1.1"},
    {MOD_INTERACT, "interact", "1.1.0"},
    {MOD_CLICKTHROUGH, "clickthrough", "1.0.3"},
    {MOD_TRANSMOGFIX, "transmogfix", "1.0.1"},
    {MOD_PERF, "perf", DP_VERSION},
    {MOD_ALLOCTRACK, "alloctrack", DP_VERSION},
    {MOD_FRAMESTATS, "framestats", DP_VERSION},
};

static int __fastcall luaGetWeirdUtilsVersion(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::isstring(L, 1)) {
        const char *name = lua::tostring(L, 1);
        if (!name) {
            lua::pushnil(L);
            return 1;
        }
        lua::getglobal(L, "WeirdUtils");
        if (lua::type(L, -1) != lua::TTABLE) {
            lua::pop(L, 1);
            lua::pushnil(L);
            return 1;
        }
        lua::pushstring(L, name);
        lua::gettable(L, -2);
        lua::remove(L, -2);
        return 1;
    }
    lua::getglobal(L, "WeirdUtils");
    return 1;
}

static void registerVersionTable() {
    lua_State L = lua::getContext();
    lua::getglobal(L, "WeirdUtils");
    if (lua::type(L, -1) != lua::TTABLE) {
        lua::pop(L, 1);
        lua::newtable(L);
    }
    for (const ModuleVersion &v : k_versions) {
        if (v.module >= 0 && !g_module_active[v.module]) continue;
        lua::pushstring(L, v.name);
        lua::pushstring(L, v.version);
        lua::settable(L, -3);
    }
    lua::setglobal(L, "WeirdUtils");
    lua::registerFunction("GetWeirdUtilsVersion", &luaGetWeirdUtilsVersion);
}

// --- DucielPerf_IsDllLoaded("name.dll") -> 1 or nil -----------------------------------
// Whether a DLL is in the process (by file name). DucielPerf.lua warns at login:
//   ClassicAPI.dll missing: the client fails to load the palettized textures
//     ducielperf generates (ground drawings show solid green) and can crash
//     decoding some palettized game textures. The DLL, not the !!!ClassicAPI
//     addon (which can be installed alone).
//   weirdperformance.dll present: its custom Lua GC works against gcload/gcdefer
//     (a load's deferred garbage was never freed: "final collection 2 ms, 0.0 MB
//     freed"), and a crash in Lua table resizes followed (allocation failure).
static int __fastcall luaIsDllLoaded(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::isstring(L, 1)) {
        const char *name = lua::tostring(L, 1);
        if (name && GetModuleHandleA(name)) {
            lua::pushnumber(L, 1);
            return 1;
        }
    }
    lua::pushnil(L);
    return 1;
}

// --- Player_LoadScriptFunctions (0x490250) / Glue_LoadScriptFunctions (0x46ABB0) ------
// Fire when the in-game (login/reload) or glue (login screen) Lua state gets
// its functions: register ours right after.
typedef void(__stdcall *VoidFn)();
static VoidFn o_playerScripts, o_glueScripts, o_logout;

static void __stdcall playerScriptsDetour() {
    // A new in-game Lua state: FrameXML, addons and SavedVariables load next.
    if (g_module_active[MOD_FRAMESTATS]) fstats::gcLoadBegin();
    perf::methodCacheNewState(); // method refs belong to the old state
    perf::guidStatsNewState();
    perf::luaCallsNewState();
    perf::eventCoalesceNewState();
    perf::luaGcNewState();
    perf::luaVmNewState();
    areacb::onNewLuaState();
    shadow::onNewLuaState(); // diff check totals so far
    perf::diskCheckLog("the UI load");
    perf::ptrCheckLog("the UI load");
    if (g_module_active[MOD_FRAMESTATS]) fstats::logPacketStats("up to the UI load");
    infolog::onNewLuaState(true);
    perf::loadTimeBegin(); // 0.9.49: UI load time by addon, logged when the world shows
    o_playerScripts();
    if (g_module_active[MOD_WORLDMARKERS]) worldmarkers::registerLua();
    if (g_module_active[MOD_INTERACT]) interact::registerLua();
    if (g_module_active[MOD_MODELS]) models::registerLua();
    if (g_module_active[MOD_MODELS]) areacb::registerLua(); // 1.3: DP_SetAreaCallback
    if (g_module_active[MOD_PERF]) perf::registerLua();
    if (g_module_active[MOD_PERF]) perf::registerM2AnimLodLua();
    if (g_module_active[MOD_PERF]) perf::registerM2DrawLua();
    if (g_module_active[MOD_ALLOCTRACK]) alloctrack::registerLua();
    if (g_module_active[MOD_FRAMESTATS]) fstats::registerLua();
    if (g_module_active[MOD_FRAMESTATS]) allocstats::registerLua(); // 1.0.1: DucielPerf_AllocStats
    netrec::registerLua();
    netlog::registerLua(); // 1.0.1: DucielPerf_NetLog (/dperf netlog)
    nested::registerLua();
    addoncase::registerLua();
    worldboss::registerLua();
    itemcache::registerLua(); // 1.0.1: DP_GetCachedItemIds (aux's item list)
    scanplayers::registerLua(); // 1.3: DP_ScanPlayers (proximity windows)
    settings_registerLua();
    shadow::registerLua(); // DucielPerf_DiffCheck
    lua::registerFunction("DucielPerf_IsDllLoaded", &luaIsDllLoaded);
    registerVersionTable();
}

static void __stdcall glueScriptsDetour() {
    perf::methodCacheNewState();
    areacb::onNewLuaState();
    perf::diskCheckLog("the login screen");
    perf::ptrCheckLog("the login screen");
    if (g_module_active[MOD_FRAMESTATS]) fstats::logPacketStats("up to the login screen");
    o_glueScripts();
    registerVersionTable();
    infolog::onGlue(); // first login screen: game, DLLs, PC
}

// --- World_HandleLogoutCleanup (0x491180) ---------------------------------------------
// Real logout/disconnect only (not /reload or zone changes).
static void __stdcall logoutDetour() {
    netlog::onWorldLeft(); // 1.0.1: the network journal to Logs\ducielperf_net.log
    netrec::onWorldLeft(); // 1.3.1: a replay ends with the connection
    if (g_module_active[MOD_WORLDMARKERS]) worldmarkers::onLogout();
    o_logout();
}

// --- SceneEnd (0x5A17A0), __thiscall(device) ------------------------------------------
// Per-frame hook shared by Interact (loot queue), Transmog Fix (timeouts), perf
// (rostercoalesce: end-of-frame roster events) and
// framestats (frame boundary for the counters and the freeze watchdog).
typedef void(__fastcall *SceneEndFn)(uint32_t, int);
static SceneEndFn o_sceneEnd;

static void __fastcall sceneEndDetour(uint32_t device, int edx) {
    if (g_module_active[MOD_INTERACT]) interact::onSceneEnd();
    if (g_module_active[MOD_TRANSMOGFIX]) transmogfix::onSceneEnd();
    if (g_module_active[MOD_PERF]) {
        perf::rosterOnSceneEnd();
        perf::eventCoalesceOnSceneEnd();
        perf::mapChunksOnSceneEnd();
        perf::m2AnimLodOnSceneEnd();
        perf::m2DrawOnSceneEnd();
        perf::luaCallsOnSceneEnd();
        perf::loadTimeOnSceneEnd();
        perf::callProbeOnSceneEnd();
        perf::ptrCheckOnSceneEnd();
    }
    netrec::onSceneEnd(); // 0.9.64: packet replay feeds here, like the roster events
    o_sceneEnd(device, edx);
    if (g_module_active[MOD_FRAMESTATS]) fstats::onFrameEnd();
    if (dptracy::on()) dptracy::frameMark(); // Tracy build with tracy=1 only (core/dptracy.h)
    infolog::onSceneEnd(); // loading screens, the world entry block
    ossched::onSceneEnd();  // first frame: main thread settings, MMCSS, state log
    shadow::onSceneEnd();   // first frame: the main thread's x87 control word and MXCSR
}

bool scripts_install() {
    bool ok = true;
    ok &= hook(0x42A320, &protectionDetour, &o_protection, "LuaProtection");
    ok &= hook(0x490250, &playerScriptsDetour, &o_playerScripts, "Player_LoadScriptFunctions");
    ok &= hook(0x46ABB0, &glueScriptsDetour, &o_glueScripts, "Glue_LoadScriptFunctions");
    ok &= hook(0x491180, &logoutDetour, &o_logout, "World_HandleLogoutCleanup");
    if (g_module_active[MOD_INTERACT] || g_module_active[MOD_TRANSMOGFIX] || g_module_active[MOD_FRAMESTATS] ||
        g_module_active[MOD_PERF] || netrec::installed())
        ok &= hook(addr::FN_SCENE_END, &sceneEndDetour, &o_sceneEnd, "SceneEnd");
    return ok;
}
