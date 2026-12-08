// M2 draw (perf_m2draw.cpp, 0.9.66): measuring of wrModels (wr_m2) and its options.
// docs/m2-draw.md.
#pragma once

namespace perf {
void m2DrawOnSceneEnd();  // SceneEnd hook (scripts.cpp): install / remove with wr_m2
void registerM2DrawLua(); // DucielPerf_GetM2DrawStats
} // namespace perf
