// Internal to the frame counters: what framestats.cpp and floattext.cpp share
// (not for other modules; their interface is framestats.h).
#pragma once

#include "framestats.h"

namespace fstats {

// Detour shapes: __thiscall functions taken as __fastcall (ECX, EDX, stack arguments).
typedef uint32_t(__fastcall *ThisFn)(uint32_t, int);
typedef uint32_t(__fastcall *This1Fn)(uint32_t, int, uint32_t);
typedef uint32_t(__fastcall *This2aFn)(uint32_t, int, uint32_t, uint32_t);
typedef uint32_t(__fastcall *This3Fn)(uint32_t, int, uint32_t, uint32_t, uint32_t);
typedef uint32_t(__fastcall *This4Fn)(uint32_t, int, uint32_t, uint32_t, uint32_t, uint32_t);

// --- framestats.cpp ----------------------------------------------------------------------
extern Frame g_cur;         // the frame being counted (main thread only)
extern char g_failed[256];  // hooks that failed in the last enable pass (for the log line)
// Puts every on-demand hook in its wanted state after an ft_* setting changed.
bool applyFtHooks();

// --- floattext.cpp: floating combat text (docs/floating-combat-text-analysis.md) ---------
// The detours framestats' on-demand hook table switches on and off ...
extern ThisFn o_ftPass, o_ftRender, o_ftRebuild, o_ftScreenRect, o_ftMove;
extern This1Fn o_ftUpdate, o_ftScale, o_ftAlpha, o_ftViewRect;
extern This2aFn o_ftWorldToScreen, o_ftHasModel, o_ftPlace;
extern This3Fn o_ftObject, o_ftPeriodicText;
extern This4Fn o_ftSpawn, o_ftPeriodicDamage, o_ftDamage;
uint32_t __fastcall ftPassDetour(uint32_t ecx, int edx);
uint32_t __fastcall ftUpdateDetour(uint32_t c, int edx, uint32_t nowMs);
uint32_t __fastcall ftRenderDetour(uint32_t ecx, int edx);
uint32_t __fastcall ftSpawnDetour(uint32_t c, int edx, uint32_t type, uint32_t text, uint32_t color, uint32_t x);
uint32_t __fastcall ftRebuildDetour(uint32_t n, int edx);
uint32_t __fastcall ftScaleDetour(uint32_t n, int edx, uint32_t age);
uint32_t __fastcall ftAlphaDetour(uint32_t n, int edx, uint32_t age);
uint32_t __fastcall ftViewRectDetour(uint32_t p, int edx, uint32_t out);
uint32_t __fastcall ftWorldToScreenDetour(uint32_t wf, int edx, uint32_t pos, uint32_t out);
uint32_t __fastcall ftScreenRectDetour(uint32_t a, int edx);
uint32_t __fastcall ftPlaceDetour(uint32_t out, int layer, uint32_t rect, uint32_t moved);
uint32_t __fastcall ftDamageDetour(uint32_t u, int edx, uint32_t g, uint32_t amount, uint32_t spell, uint32_t crit);
uint32_t __fastcall ftMoveDetour(uint32_t s, int edx);
uint32_t __fastcall ftObjectDetour(uint32_t mask, int file, uint32_t lo, uint32_t hi, uint32_t line);
uint32_t __fastcall ftHasModelDetour(uint32_t model, int edx, uint32_t a, uint32_t b);
uint32_t __fastcall ftPeriodicDamageDetour(uint32_t u, int edx, uint32_t g, uint32_t a, uint32_t s, uint32_t c);
uint32_t __fastcall ftPeriodicTextDetour(uint32_t u, int edx, uint32_t g, uint32_t k, uint32_t s);
// ... the settings that decide which of them are wanted ...
extern int g_ft_cap;       // ft_cap, 0 = off
extern int g_ft_merge;     // ft_merge threshold, 0 = off
extern int g_ft_projcache; // ft_projcache: 0 off, 1 on, 2 verify
extern int g_ft_merge_heals; // ft_mergeheals (startup value from ducielperf.cfg)
// ... and ft_life_ms, applied at the first frame end when set before it.
extern bool g_ft_life_pending;
void applyFtLife();

} // namespace fstats
