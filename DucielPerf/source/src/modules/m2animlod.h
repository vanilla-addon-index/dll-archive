// M2 animation LOD (perf_m2animlod.cpp, 0.9.65): kept out of perf.h so the part
// stays self-contained (rules: m2animlod_core.h, docs/m2-animlod.md).
#pragma once

namespace perf {
bool m2AnimLodOn();
bool setM2AnimLod(bool on);  // live; the call sites are redirected at the next SceneEnd
void m2AnimLodOnSceneEnd();  // SceneEnd hook (scripts.cpp): config, install, protected models
void registerM2AnimLodLua(); // DucielPerf_GetM2AnimStats
} // namespace perf
