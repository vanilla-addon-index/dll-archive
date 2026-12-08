// Glyph cache pages 4x taller: no name jitter and no text rebuild storm in
// crowds. The analysis and the patched sites are in glyphcache_core.h.
#include <string.h>

#include "../core/core.h"
#include "glyphcache_core.h"
#include "modules.h"

namespace glyphcache {
namespace {

// The game's graphics device (read by 0x58A230). Zero until the game creates
// it; glyph pages (textures) cannot exist before.
constexpr uintptr_t ADDR_GX_DEVICE = 0x00C0ED38;

alignas(16) uint8_t g_staging[STAGING_SIZE];
const float g_vscale = 1.0f / PAGE_H;
bool g_active;


} // namespace

bool active() { return g_active; }

bool install() {
    if (!config_int("glyphcache", 1)) {
        LOG("glyphcache: left unchanged (glyphcache=0 in ducielperf.cfg)");
        return false;
    }
    if (*(volatile uint32_t *)ADDR_GX_DEVICE != 0) {
        // Loaded after the game started: pages of the old size may exist, and
        // all pages must have one size.
        LOG("glyphcache: the game's graphics are already running (DLL loaded late), not patched");
        return false;
    }
    uint32_t staging = (uint32_t)(uintptr_t)g_staging, vscale = (uint32_t)(uintptr_t)&g_vscale;
    int bad = -1;
    if (!apply(read_code, write_code, staging, vscale, &bad)) {
        LOG("glyphcache: unexpected bytes at %s (0x%X; another DLL or another client build), not patched",
            bad >= 0 ? k_sites[bad].name : "?", bad >= 0 ? k_sites[bad].va : 0);
        return false;
    }
    g_active = true;
    LOG("glyphcache: glyph pages %ux%u (game: 256x256), %d sites patched", PAGE_W, PAGE_H, N_SITES);
    return true;
}

} // namespace glyphcache
