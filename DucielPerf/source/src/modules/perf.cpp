#include "perf.h"

#include "../core/core.h"
#include "capianim.h"
#include "modules.h"

namespace perf {

bool install() {
    if (!module_mutex_acquire("weirdperformance")) return false;
    bool inflate = installInflate();
    bool cache = installFileCache();
    bool diskcheck = installDiskCheck();
    bool walkskip = installWalkSkip();
    bool loadtime = installLoadTime();
    bool loadbar = installLoadBar();
    bool strings = installStrings();
    bool strbuf = installStrBuf();
    bool svwrite = installSvWrite();
    bool framelevel = installFrameLevel();
    bool loadsleep = installLoadSleep();
    bool loadwait = installLoadWait();
    bool layoutqueue = installLayoutQueue();
    bool uimerge = installUiMerge();
    bool roster = installRosterCoalesce();
    bool events = installEventCoalesce();
    bool mapchunks = installMapChunks();
    bool methodcache = installMethodCache();
    bool luagc = installLuaGc();
    bool luavm = installLuaVm();
    bool mousepick = installMousePick();
    bool visibleitem = installVisibleItem();
    bool heallog = installHealLog();
    bool ptrcheck = installPtrCheck();
    installGroupDiag();
    LOG("perf: decompression %s, file cache %s, folder walk skip %s, UI load timing %s, loading screen redraws %s, Lua strings %s, string buffers %s, SavedVariables writes %s, frame levels %s, loader sleep %s, loading wait %s, layout queue %s, UI draw merge %s, roster events %s, unit events %s, map chunks %s, method lookups %s, weak tables %s, mouse pick %s",
        inflate ? "on" : "off", cache ? "on" : "off", walkskip ? "on" : "off", loadtime ? "on" : "off", loadbar ? "throttled" : "unchanged", strings ? "on" : "off", strbuf ? "on" : "off",
        svwrite ? "buffered" : "unchanged", framelevel ? "one-pass" : "unchanged",
        loadsleep ? "Sleep(0)" : "unchanged", loadwait ? "Sleep(0)" : "unchanged", layoutqueue ? "fast" : "unchanged",
        uimerge ? (g_sw_uimerge.on ? "on" : "installed, off") : "unchanged",
        roster ? "coalesced" : "unchanged", events ? "coalesced" : "unchanged", mapchunks ? "faster" : "unchanged", methodcache ? "cached" : "unchanged", luagc ? "freed (5.0.3 fix)" : "unchanged",
        mousepick ? (g_sw_mousepick.on ? "reused" : "installed, off") : "unchanged");
    return inflate || cache || diskcheck || walkskip || loadtime || loadbar || strings || strbuf || svwrite || framelevel || loadsleep || loadwait || layoutqueue || uimerge || roster || events || mapchunks || methodcache || luagc || mousepick || visibleitem || heallog || luavm || ptrcheck;
}

// Every part's Lua functions, at each new in-game Lua state (scripts.cpp).
void registerLua() {
    registerStrBufLua();
    registerFrameLevelLua();
    registerLayoutQueueLua();
    registerUiMergeLua();
    registerRosterCoalesceLua();
    registerEventCoalesceLua();
    registerMapChunksLua();
    registerMethodCacheLua();
    registerStringsLua();
    registerGuidStatsLua();
    registerHookMapLua();
    capianim::registerLua();
    registerLuaCallsLua();
    registerLuaGcLua();
    registerLuaVmLua();
    registerCallProbeLua();
    registerScriptTimeLua();
    registerMousePickLua();
    registerVisibleItemLua();
    registerHealLogLua();
}

} // namespace perf
