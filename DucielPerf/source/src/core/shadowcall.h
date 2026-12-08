// Shadow calls, DLL side (docs/shadowcall.md): settings, hooks, the diff log
// (Logs\ducielperf_diff.log), summaries and the Lua function. The mechanism
// itself is shadowcall_core.h.
//
// Settings in ducielperf.cfg:
//   shadow_<key>=0|1|2   per target: 0 off (default, no hook), 1 replacement on, 2 check
//   diffcheck_every=64   check one call in N
//   diffcheck_log=8      mismatches per target written in detail
//
// Lua:  DucielPerf_DiffCheck()              -> number of targets; every target's totals to the logs
//       DucielPerf_DiffCheck(key [, mode])  -> table of the target's totals, after setting
//                                              mode ("off", "on", "check" or 0, 1, 2) when given
#pragma once

#include <stdint.h>

#include "shadowcall_core.h"

namespace shadow {

// Startup only (DLL_PROCESS_ATTACH, before hooks_enable_all). Reads the
// target's settings and creates its hook unless its mode is off. detour is the
// target's one-line detour, orig the address of its Target::orig.
bool add(TargetBase &t, const char *key, uintptr_t addr, void *detour, void **orig);
bool setMode(TargetBase &t, Mode m); // main thread
void logSummary(const char *why);    // every target that has run in check mode
void onNewLuaState();                // totals so far to the logs
void onSceneEnd();                   // first frame: the main thread's FPU state to ducielperf.log
void registerLua();
Sink diffLog(); // writes to Logs\ducielperf_diff.log (opened at the first write)

} // namespace shadow

namespace shadowtargets {
void install();                 // modules/shadow_normalize.cpp: the targets (normalize demo, particlefill)
void logStats(const char *why); // the targets' own counters to ducielperf.log
} // namespace shadowtargets
