// Shadow call targets (docs/shadowcall.md). One so far, a demo of the facility:
// the client's vector normalize 0x6720F0 (normalize_core.h) against an SSE2
// port that is bit-exact under the client's x87 control word.
//
//   shadow_normalize=2 in ducielperf.cfg, or /run DucielPerf_DiffCheck("normalize", "check")
#include <string.h>

#include "../core/core.h"
#include "../core/shadowcall.h"
#include "normalize_core.h"
#include "fxcache.h"
#include "particlefill.h"

namespace shadowtargets {

namespace {

shadow::Target<normalize::Fn> g_normalize;

void __fastcall normalizeDetour(float *v, uint32_t edx) {
    shadow::call<&normalize::declare>(g_normalize, v, edx);
}

// The client's bytes, with the 1.0f it divides by still at 0x7FF9D8.
bool normalizeIntact() {
    return memcmp((const void *)normalize::ADDR, normalize::k_bytes, sizeof normalize::k_bytes) == 0 &&
           *(const float *)0x7FF9D8 == 1.0f;
}

} // namespace

void install() {
    particlefill::install(); // particle vertices 0x7B3A10, shadow_particlefill
    g_normalize.name = "normalize";
    g_normalize.repl = &normalize::replDouble;
    if (!normalizeIntact()) {
        LOG("shadow: normalize 0x6720F0 has unexpected bytes (another DLL?), not a target");
        return;
    }
    shadow::add(g_normalize, "normalize", normalize::ADDR, (void *)&normalizeDetour, (void **)&g_normalize.orig);
}

void logStats(const char *why) {
    particlefill::logStats(why);
    fxcache::logStats(why); // not a shadow target, but logged at the same points
}

} // namespace shadowtargets
