// Particle vertex builder replacement (particlefill.cpp, docs/m2-draw.md): shadow target
// "particlefill" on the client's 0x7B3A10.
#pragma once

namespace particlefill {
void install();                 // startup (shadowtargets::install)
void logStats(const char *why); // counters to ducielperf.log
int mode();                     // 0 off, 1 the port, 2 check (shadow_particlefill)
bool setMode(int m);            // main thread; false when the target is not installed
} // namespace particlefill
