// Embedded file table. Data is pulled in at compile time with .incbin; paths
// are relative to the project root (the build script runs from there).
#include "embedded.h"

#include "../modules/modules.h"

// build.sh passes a hash of every file below, so the compiler cache (which does not
// track .incbin inputs) rebuilds this object whenever one of them changes.
#ifndef DP_ASSETS_HASH
#define DP_ASSETS_HASH "unknown"
#endif
extern "C" const char g_embedded_assets_hash[] = DP_ASSETS_HASH;

#define INCBIN(sym, file)                                                                \
    __asm__(".section .rdata,\"dr\"\n"                                                   \
            ".p2align 2\n"                                                               \
            ".globl _" #sym "\n"                                                         \
            "_" #sym ":\n"                                                               \
            ".incbin \"" file "\"\n"                                                     \
            ".globl _" #sym "_end\n"                                                     \
            "_" #sym "_end:\n"                                                           \
            ".byte 0\n"                                                                  \
            ".text\n");                                                                  \
    extern "C" const unsigned char sym[];                                                \
    extern "C" const unsigned char sym##_end[];

// --- World Markers addon -----------------------------------------------------
INCBIN(wm_toc, "assets/addons/WeirdUtils_WorldMarkers/WeirdUtils_WorldMarkers.toc")
INCBIN(wm_lua, "assets/addons/WeirdUtils_WorldMarkers/WorldMarkers.lua")
INCBIN(wm_bind, "assets/addons/WeirdUtils_WorldMarkers/Bindings.xml")

// --- World Markers models and textures --------------------------------------
INCBIN(wm_cyan, "assets/files/Spells/Raid_UI_FX_Cyan.m2")
INCBIN(wm_green, "assets/files/Spells/Raid_UI_FX_Green.m2")
INCBIN(wm_purple, "assets/files/Spells/Raid_UI_FX_Purple.m2")
INCBIN(wm_red, "assets/files/Spells/Raid_UI_FX_Red.m2")
INCBIN(wm_yellow, "assets/files/Spells/Raid_UI_FX_Yellow.m2")
INCBIN(wm_grad2c2, "assets/files/Spells/GRAD2C2.BLP")
INCBIN(wm_grad2d, "assets/files/Spells/GRAD2D.BLP")
INCBIN(wm_firebeam, "assets/files/Spells/NEXUS_FIREBEAM_FAINT_SQUARE_ORA.BLP")
INCBIN(wm_rt_diamond, "assets/files/Spells/RaidTarget_Diamond.blp")
INCBIN(wm_rt_square, "assets/files/Spells/RaidTarget_Square.blp")
INCBIN(wm_rt_star, "assets/files/Spells/RaidTarget_Star.blp")
INCBIN(wm_rt_triangle, "assets/files/Spells/RaidTarget_Triangle.blp")
INCBIN(wm_rt_x, "assets/files/Spells/RaidTarget_X.blp")
INCBIN(wm_flare, "assets/files/Spells/T_VFX_FLARE05_32ALPHA.BLP")
INCBIN(wm_border6, "assets/files/World/Expansion01/Doodads/Zulaman/Doors/T_VFX_BORDER6.BLP")
INCBIN(wm_fire03, "assets/files/World/Expansion01/Doodads/Zulaman/Doors/T_VFX_FIRE03_A.BLP")

// --- DucielPerf settings addon (always served) ---------------------------------
INCBIN(dp_toc, "assets/addons/DucielPerf/DucielPerf.toc")
INCBIN(dp_lua, "assets/addons/DucielPerf/DucielPerf.lua")

// --- DucielReplay addon (served while the replay hooks are on, setting replay) ------
INCBIN(dr_toc, "assets/addons/DucielReplay/DucielReplay.toc")
INCBIN(dr_lua, "assets/addons/DucielReplay/DucielReplay.lua")

// --- Interact addon (key bindings) -------------------------------------------
INCBIN(ia_toc, "assets/addons/WeirdUtils_Interact/WeirdUtils_Interact.toc")
INCBIN(ia_lua, "assets/addons/WeirdUtils_Interact/Interact.lua")
INCBIN(ia_bind, "assets/addons/WeirdUtils_Interact/Bindings.xml")

#define F(path, sym, mod) {path, sym, sym##_end, mod}

const EmbeddedFile g_embedded_files[] = {
    F("Interface\\AddOns\\WeirdUtils_WorldMarkers\\WeirdUtils_WorldMarkers.toc", wm_toc, MOD_WORLDMARKERS),
    F("Interface\\AddOns\\WeirdUtils_WorldMarkers\\WorldMarkers.lua", wm_lua, MOD_WORLDMARKERS),
    F("Interface\\AddOns\\WeirdUtils_WorldMarkers\\Bindings.xml", wm_bind, MOD_WORLDMARKERS),
    F("Spells\\Raid_UI_FX_Cyan.m2", wm_cyan, MOD_WORLDMARKERS),
    F("Spells\\Raid_UI_FX_Green.m2", wm_green, MOD_WORLDMARKERS),
    F("Spells\\Raid_UI_FX_Purple.m2", wm_purple, MOD_WORLDMARKERS),
    F("Spells\\Raid_UI_FX_Red.m2", wm_red, MOD_WORLDMARKERS),
    F("Spells\\Raid_UI_FX_Yellow.m2", wm_yellow, MOD_WORLDMARKERS),
    F("Spells\\GRAD2C2.BLP", wm_grad2c2, MOD_WORLDMARKERS),
    F("Spells\\GRAD2D.BLP", wm_grad2d, MOD_WORLDMARKERS),
    F("Spells\\NEXUS_FIREBEAM_FAINT_SQUARE_ORA.BLP", wm_firebeam, MOD_WORLDMARKERS),
    F("Spells\\RaidTarget_Diamond.blp", wm_rt_diamond, MOD_WORLDMARKERS),
    F("Spells\\RaidTarget_Square.blp", wm_rt_square, MOD_WORLDMARKERS),
    F("Spells\\RaidTarget_Star.blp", wm_rt_star, MOD_WORLDMARKERS),
    F("Spells\\RaidTarget_Triangle.blp", wm_rt_triangle, MOD_WORLDMARKERS),
    F("Spells\\RaidTarget_X.blp", wm_rt_x, MOD_WORLDMARKERS),
    F("Spells\\T_VFX_FLARE05_32ALPHA.BLP", wm_flare, MOD_WORLDMARKERS),
    F("World\\Expansion01\\Doodads\\Zulaman\\Doors\\T_VFX_BORDER6.BLP", wm_border6, MOD_WORLDMARKERS),
    F("World\\Expansion01\\Doodads\\Zulaman\\Doors\\T_VFX_FIRE03_A.BLP", wm_fire03, MOD_WORLDMARKERS),
    F("Interface\\AddOns\\WeirdUtils_Interact\\WeirdUtils_Interact.toc", ia_toc, MOD_INTERACT),
    F("Interface\\AddOns\\WeirdUtils_Interact\\Interact.lua", ia_lua, MOD_INTERACT),
    F("Interface\\AddOns\\WeirdUtils_Interact\\Bindings.xml", ia_bind, MOD_INTERACT),
    F("Interface\\AddOns\\DucielPerf\\DucielPerf.toc", dp_toc, -1),
    F("Interface\\AddOns\\DucielPerf\\DucielPerf.lua", dp_lua, -1),
    F("Interface\\AddOns\\DucielReplay\\DucielReplay.toc", dr_toc, MOD_REPLAY),
    F("Interface\\AddOns\\DucielReplay\\DucielReplay.lua", dr_lua, MOD_REPLAY),
};
const size_t g_embedded_file_count = sizeof g_embedded_files / sizeof g_embedded_files[0];

const EmbeddedAddon g_embedded_addons[] = {
    {"WeirdUtils_WorldMarkers", MOD_WORLDMARKERS, true},
    {"WeirdUtils_Interact", MOD_INTERACT, false},
    {"DucielPerf", -1, false},
    {"DucielReplay", MOD_REPLAY, false},
};
const size_t g_embedded_addon_count = sizeof g_embedded_addons / sizeof g_embedded_addons[0];
