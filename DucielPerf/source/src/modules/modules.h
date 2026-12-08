// Feature modules. Each install() claims its WeirdUtils-compatible mutex and
// queues its hooks; it returns false (and stays inactive) if another DLL
// already owns the module.
#pragma once

#include "../core/lua.h"

enum ModuleId {
    MOD_WORLDMARKERS,
    MOD_INTERACT,
    MOD_CLICKTHROUGH,
    MOD_TRANSMOGFIX,
    MOD_PERF,
    MOD_FIXES,
    MOD_ALLOCTRACK,
    MOD_FRAMESTATS,
    MOD_MODELS,
    MOD_REPLAY, // netrec: world packet record and replay (DucielReplay)
    MOD_COUNT
};

extern bool g_module_active[MOD_COUNT];

struct EmbeddedFile;

namespace worldmarkers {
bool install();
void registerLua();
void onLogout();
void remove();
// 0.9.59: the markers' on-top models (Spells\Raid_UI_FX_*_DPTop.m2), else nullptr.
const EmbeddedFile *findTopFile(const char *path);
// 0.9.61: world markers and raid target icons outside a group (setting solo_markers).
extern volatile bool g_solo_markers;
// 0.9.62: raid target icons drawn through walls (setting raid_icons_walls); off: hidden out of sight.
extern volatile bool g_icons_through_walls;
} // namespace worldmarkers

namespace interact {
bool install();
void registerLua();
void onSceneEnd();
} // namespace interact

namespace clickthrough {
bool install();
extern volatile bool g_on; // live switch (hooks stay installed)
} // namespace clickthrough

namespace transmogfix {
bool install();
void onSceneEnd();
} // namespace transmogfix

namespace perf {
// Claims WeirdUtils' "weirdperformance" mutex, so an old weirdutils.dll also
// skips its whole performance module (including its custom Lua GC).
bool install();
void registerLua(); // every perf part's Lua functions (perf.cpp)
} // namespace perf

namespace fixes {
// Client bug fixes applied as byte patches (no mutex: nothing to share).
bool install();
bool exitFixActive();
bool hangFixActive();    // text freeze fixes (texthang_core.h)
bool texGuardActive(); // textures larger than the game's shared decode buffer (texbuf_core.h)
} // namespace fixes

namespace glyphcache {
// Glyph cache pages 256x1024 instead of 256x256 (byte patches at DLL load,
// before the game creates any page; see glyphcache_core.h).
bool install();
bool active();
} // namespace glyphcache

namespace alloctrack {
// Per-addon Lua allocation accounting; off until switched on from Lua.
bool install();
void registerLua();
bool isOn();
bool setOn(bool on);
} // namespace alloctrack

struct EmbeddedFile;
namespace models {
// World models for addons (DP_SpawnModel, DP_AttachModel...) and generated rings.
// world_hooks_shared: worldmarkers owns the world update/cleanup hooks and calls
// onWorldUpdate/onWorldCleanup from its detours.
bool install(bool world_hooks_shared);
void registerLua();
void onWorldUpdate();
void onWorldCleanup();
void remove();
const EmbeddedFile *findGeneratedFile(const char *path); // Spells\DPRing*, else nullptr
// Target selection circle size: 0 = game's (model size), 1 = combat reach, 2 = bounding radius.
extern volatile int g_hitbox_circle;
// 0.9.58: most of the model pool one addon may hold, percent (0 = no cap); setting models_addon_cap.
void setAddonCap(int pct);
int addonCap();
} // namespace models
