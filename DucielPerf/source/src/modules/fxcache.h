// Ground effect query cache (fxcache.cpp, docs/m2-draw.md): settings fxcache (0 off, 1 on,
// 2 check) and fxcache_ms.
#pragma once

namespace fxcache {
void install();                 // startup, main thread
int mode();
bool setMode(int m);            // main thread
void logStats(const char *why); // counters to ducielperf.log
} // namespace fxcache
