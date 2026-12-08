// OS scheduling settings (§4.8 of docs/wow-1.12-performance-horizons.md):
// P-cores, power throttling, timer resolution, MMCSS, working-set floor.
// See ossched.cpp for the cfg keys and ossched_core.h for the logic.
#pragma once

namespace ossched {
void install();    // DllMain, after config_cache_begin: process settings, and thread settings when on the main thread
void onSceneEnd(); // main thread, every frame: first frame only (thread settings if not done, MMCSS, state log)
void remove();     // DLL unload (not process exit): timeEndPeriod, MMCSS revert
// cfg values read at start (settings table: restart to change)
int keyPcores();
int keyNothrottle();
int keyTimer();
int keyMmcss();
int keyWsmin();
} // namespace ossched
