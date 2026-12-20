// Performance module: independent parts, each in its own perf_<part>.cpp with its own
// hooks, installed by perf::install() (perf.cpp) and switched by settings.cpp. Ported
// from WeirdUtils' weirdperformance at first (only these parts; its custom Lua
// allocator and GC are not used), then grown. The pure logic of most parts is in a
// <part>_core.h header, tested on the host (tests/).
//
// One block per part below: what the file does, then its interface. Two parts keep
// their own headers: m2animlod.h and m2draw.h.
#pragma once

#include <stdint.h>

namespace perf {

// --- Live switches -----------------------------------------------------------------------
// A part whose hooks were installed at startup can be switched off and on live: its
// detours then call the client's code directly. Each g_sw_<part> is defined in its part.
struct Switch {
    bool installed;
    volatile bool on;
    bool active() const { return installed && on; }
};
extern Switch g_sw_inflate, g_sw_filecache, g_sw_strings, g_sw_svwrite, g_sw_framelevel, g_sw_loadsleep,
    g_sw_loadwait, g_sw_layoutqueue, g_sw_rostercoalesce, g_sw_wmosort, g_sw_chunkthrottle, g_sw_chunkcull,
    g_sw_methodcache, g_sw_strlit, g_sw_weakfix, g_sw_allocidx, g_sw_walkskip, g_sw_loadbar, g_sw_luacache,
    g_sw_scripttime, g_sw_uimerge, g_sw_mousepick, g_sw_visibleitem, g_sw_heallog, g_sw_luavm, g_sw_luahget,
    g_sw_ptrcheck;

void registerLua(); // perf.cpp: every part's Lua functions, at each new in-game Lua state

// =========================================================================================
// Loading: game files, addons, loading screens
// =========================================================================================

// --- perf_inflate.cpp: libdeflate for MPQ zlib blocks (inflate) ---------------------------
bool installInflate();

// --- perf_filecache.cpp: MPQ file-lookup cache (filecache) ------------------------------
bool installFileCache();

// --- perf_diskcheck.cpp: counts the disk check 0x646D90 by folder (log only) -------------
bool installDiskCheck();
void diskCheckLog(const char *when); // ducielperf.log: checks since the last call, top folders; starts over

// --- perf_walkskip.cpp: the loose-file walk 0x646910 leaves out non-game folders ----------
bool installWalkSkip();
long walkSkipTake(); // folders skipped since the last call

// --- perf_loadbar.cpp: loading screen redrawn at most every 50 ms (loadbar) --------------
bool installLoadBar();
void loadBarTake(long *drawn, long *skipped); // since the last call

// --- perf_loadsleep.cpp: Sleep(1) -> Sleep(0) in the file loader and the loading wait -----
// One setting, loadsleep, for both patches.
bool installLoadSleep(); // loader thread, after each file
bool installLoadWait();  // loading-screen wait loop
bool setLoadSleep(bool on);
bool loadSleepOn();
bool loadSleepInstalled();

// --- perf_svwrite.cpp: buffered SavedVariables writes (svwrite) --------------------------
bool installSvWrite();

// --- perf_loadtime.cpp: UI load time by addon and file; script handler time (scripttime) -
bool installLoadTime();
void loadTimeBegin();      // new in-game Lua state: start timing
void loadTimeOnSceneEnd(); // first frame in the world: log and stop
void registerScriptTimeLua(); // scripttime_core.h
// Per frame and per addon, for netrec's benchmark spikes (main thread).
struct ScriptFrameFn {
    const char *key, *owner; // "<file>:<line>", addon (valid until the next UI load)
    double ms;
    uint32_t calls;
};
bool scriptFrameTiming(bool on); // per-frame tallies on/off; false when scripttime is not running
double scriptFrameTop(ScriptFrameFn *out, int *n); // this frame's slowest functions (in: room, out: count); all ms
void scriptFrameOwners(int64_t *ticks, int cap);   // this frame's ticks per owner index, added (cap >= owners)
void scriptFrameClear();                           // start the next frame
// Owners so far: names, exclusive ticks and runs since the last reset (by owner index); returns the count.
int scriptOwners(const char **names, int64_t *ticks, uint32_t *calls, int cap);

// --- perf_luacache.cpp: compiled Lua cache (luacache) ----------------------------------
// Runs inside perf_loadtime.cpp's luaL_loadbuffer hook.
typedef int(__fastcall *LoadBufferFn)(void *L, const char *buf, uint32_t size, const char *name);
bool luaCacheConfigured();
void luaCacheInstalled(); // the loadbuffer hook is in place
int luaCacheLoad(void *L, const char *buf, uint32_t size, const char *name, LoadBufferFn orig);
void luaCacheTake(long *hits, long *stored, long *refused); // since the last call

// =========================================================================================
// Lua: strings, memory, interpreter
// =========================================================================================

// --- perf_strings.cpp: Lua string speedups (luastrings) and plain-text gsub/gfind (strlit)
bool installStrings();
void registerStringsLua(); // DucielPerf_GetStringStats

// --- perf_strbuf.cpp: garbage-free luaL_Buffer (strbuf, startup only) --------------------
bool installStrBuf();
bool strbufInstalled();
void registerStrBufLua(); // DucielPerf_GetStringBufferStats

// --- perf_luagc.cpp: weak-table leak fix (weakfix), allocator chunk index (allocidx) ------
bool installLuaGc();
void luaGcNewState(); // a new Lua state: totals to the log
void registerLuaGcLua();

// --- perf_luavm.cpp: Lua interpreter (luavm) and table lookups (luahget) rebuilt ---------
// docs/luavm.md.
bool installLuaVm();
void luaVmNewState(); // a new Lua state: integrity check again, totals to the log
// 1.0: the detours are in place only while a switch is on. These switch live (false: it
// stays off); luaVmHold keeps both detours in while a benchmark flips the switches.
bool setLuaVm(bool on);
bool setLuaHGet(bool on);
bool luaVmHold(bool hold);
void registerLuaVmLua();

// --- perf_methodcache.cpp: frame method lookup cache (methodcache, methodcache_core.h) ----
bool installMethodCache();
bool setMethodCache(bool on); // check mode: DucielPerf_MethodCacheCheck (not saved)
void methodCacheNewState();   // a new Lua state starts (scripts.cpp)
void registerMethodCacheLua();

// =========================================================================================
// Interface
// =========================================================================================

// --- perf_framelevel.cpp: one-pass frame-level compaction (framelevel) -------------------
bool installFrameLevel();
void registerFrameLevelLua();

// --- perf_layoutqueue.cpp: faster CLayoutFrame layout queue 0x7681B0 (layoutqueue) -------
bool installLayoutQueue();
bool setLayoutQueue(bool on);
void registerLayoutQueueLua();

// --- perf_uimerge.cpp: UI batch draw 0x76FB00, one draw per run of same-state entries ----
bool installUiMerge();
bool setUiMerge(bool on);
void registerUiMergeLua();

// --- perf_mousepick.cpp: world mouse pick reused under a still cursor (mousepick_ms) -----
bool installMousePick();
void registerMousePickLua(); // DucielPerf_MousePick

// =========================================================================================
// Events and server messages (raids, big pulls)
// =========================================================================================

// --- perf_rostercoalesce.cpp: roster events at most once per frame + once at frame end ----
bool installRosterCoalesce();
bool rosterCoalesceOn();
bool setRosterCoalesce(bool on);
void rosterOnSceneEnd(); // SceneEnd hook (scripts.cpp), before the client's
void registerRosterCoalesceLua();
bool rosterEnsureDetour();   // the 0x703E50 detour for /dperf events, coalescing left as set
extern uint32_t g_signal0Id; // argument-less event being dispatched (0xFFFFFFFF: none)

// --- perf_eventcoalesce.cpp: unit and bag event coalescing (coalesce_*), /dperf events ----
// UNIT_AURA / UNIT_HEALTH / power / BAG_UPDATE at most once per (event, arg1) per frame +
// once at frame end (docs/event-dispatch.md).
bool installEventCoalesce();
int eventCoalesceGet(int cls); // eventcoalesce::Class: 0 aura, 1 health, 2 power, 3 bags
bool eventCoalesceSet(int cls, bool on);
void eventCoalesceOnSceneEnd(); // SceneEnd hook, after rosterOnSceneEnd
void eventCoalesceNewState();   // a /reload stops /dperf events (report to the log)
void registerEventCoalesceLua();
extern volatile bool g_eventStatsOn; // /dperf events measuring
void eventStatsSignal(uint32_t id);  // one dispatcher call of event `id` (not a coalesced drop)

// --- perf_ptrcheck.cpp: nampower's pointer checks without VirtualQuery (np_ptrcheck) ------
bool installPtrCheck();
void ptrCheckOnSceneEnd();          // first frame: nampower loaded after ducielperf
void ptrCheckRemove();              // DLL unload: nampower's import as it was
void ptrCheckLog(const char *when); // ducielperf.log, ducielperf_info.log: checks since the last call

// --- perf_visibleitem.cpp: others' visible item changes skip your inventory UI refresh -----
bool installVisibleItem();
bool setVisibleItemSkipUi(bool on);
void registerVisibleItemLua(); // DucielPerf_VisibleItemSkipUi

// --- perf_heallog.cpp: Vampirism heal log messages dropped (vamp_hide) -------------------
bool installHealLog();
bool setHideVampirism(bool on);
void registerHealLogLua(); // DucielPerf_HideVampirism

// =========================================================================================
// World (long view distance)
// =========================================================================================

// --- perf_mapchunks.cpp: wmPass3 savings: wmosort, chunkthrottle, chunkcull ---------------
// docs/far-clip.md. chunkcull: render work only for chunks in the view, lifetime work on a
// slow sweep, WMO stamp.
bool installMapChunks();
bool wmoSortOn();
bool setWmoSort(bool on);
bool chunkThrottleOn();
bool setChunkThrottle(bool on);
bool chunkCullOn();
bool setChunkCull(bool on);
bool chunkCullDepthOn();
bool setChunkCullDepth(bool on);
bool chunkCull3dOn();
bool setChunkCull3d(bool on);
bool chunkCullVerifyOn();
bool setChunkCullVerify(bool on);
void mapChunksOnSceneEnd(); // SceneEnd hook (scripts.cpp)
void registerMapChunksLua();

// =========================================================================================
// Diagnostics (on demand)
// =========================================================================================

// --- perf_guidstats.cpp: GUID lookup measurement (/dperf guid) ---------------------------
void registerGuidStatsLua();
void guidStatsNewState(); // a new Lua state: stop and log a running measurement

// --- perf_luacalls.cpp: Lua -> C call measurement (/dperf lua) ---------------------------
void registerLuaCallsLua();
void luaCallsOnSceneEnd(); // applies start/stop between frames (scripts.cpp)
void luaCallsNewState();

// --- hookmap.cpp: /dperf hooks (who patches what), /dperf modsample (diag builds) --------
void registerHookMapLua();

// --- Investigation tools: compiled only in diag builds (./build.sh diag, DP_DIAG) --------
// Other builds get the empty stand-ins below, so callers need no #ifdef.
#ifdef DP_DIAG
// hookmap.cpp: main-thread time by module over s seconds; nullptr = started, else why not.
const char *moduleSampleStart(double secs, const char *label);
// perf_groupdiag.cpp: PARTY_MEMBERS_CHANGED of SMSG_GROUP_LIST timed per frame (groupdiag=1).
bool installGroupDiag();
// perf_callprobe.cpp: where a Lua call's time goes in game (DucielPerf_CallProbe, callprobe=<s>).
void registerCallProbeLua();
bool callProbePending();    // callprobe=<s> set and not run yet (netrec: autologin)
void callProbeOnSceneEnd(); // scripts.cpp
#else
inline const char *moduleSampleStart(double, const char *) { return "not in this build (diag builds only)"; }
inline bool installGroupDiag() { return false; }
inline void registerCallProbeLua() {}
inline bool callProbePending() { return false; }
inline void callProbeOnSceneEnd() {}
#endif

} // namespace perf
