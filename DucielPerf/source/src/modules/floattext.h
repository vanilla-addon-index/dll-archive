// Floating combat text settings (floattext.cpp, docs/floating-combat-text-analysis.md).
// The code lives in namespace fstats because its detours feed the frame counters
// (framestats_internal.h); this is its interface for the rest of the DLL. All live.
#pragma once

namespace fstats {

// Floating combat text (0.9.12, floattext_core.h): ft_life_ms (0 = the
// client's 1500 ms) and ft_cap (0 = no cap). Both apply live.
int ftLifeMs();
bool setFtLifeMs(int ms);
int ftCap();
bool setFtCap(int cap);
// 0.9.13: ft_projcache (0 off, 1 on, 2 verify: run both, keep the client's, count
// differences; ftplace_core.h) and ft_merge (0 off, else the threshold N; ftmerge_core.h).
int ftProjCache();
bool setFtProjCache(int mode);
int ftMerge();
bool setFtMerge(int n);
int ftMergeHeals();            // 0.9.24: ft_mergeheals (SuperWoW heal numbers merged too)
bool setFtMergeHeals(bool on);

} // namespace fstats
