// Tracy timeline (docs/measuring.md, "Tracy"): the site timer's sections as
// Tracy zones on the main thread, and one Tracy frame per rendered frame.
//
// Only in a build made with `./build.sh tracy` (defines DP_TRACY and links
// the Tracy 0.15.0 client from third_party/tracy). In that build it is still
// off until ducielperf.cfg has `tracy=1` (read once at start-up). A normal
// build has none of this: every call below is an empty inline function.
//
// With tracy=1: the Tracy client starts at the first SceneEnd (not in
// DllMain: it starts threads), listens on localhost:8086 only, and sends
// nothing until a Tracy profiler 0.15.x connects (on demand). Zones on the
// main thread, nested as the client nests the calls:
//   - the site timer slots while they are timing (wr_counters / wr_deep),
//     named like /dperf wr (wrScene, wrDoodadShadow, ...);
//   - the framestats detours opened with fstats::begin(Counter) (packets, UI,
//     world, files, GC, floating text, ...) and present, named like the
//     counters (only while the frame counters are counting).
#pragma once

#include <stdint.h>

namespace dptracy {

#ifdef DP_TRACY

extern bool g_on; // tracy=1 in a Tracy build; fixed after init()

void init();                                // start-up, inside config_cache_begin/end
void siteTarget(int slot, uintptr_t target); // sitetimer::setTarget: the callee's address, for the zone
void siteName(int slot, const char *name);  // sitetimer::setName: the zone's name (a string that lives forever)
void zoneBegin(int slot);                   // sitetimer enter, main thread, timed calls only
void zoneEnd();                             // sitetimer leave, paired with zoneBegin
void frameMark();                           // SceneEnd, main thread
// A counter's zone, main thread. counterEnd closes it only when the newest
// open counter zone has the same id and t0, so a begin without its end (or an
// end without a zone) never unbalances the zones.
void counterBegin(int id, const char *name, int64_t t0);
void counterEnd(int id, int64_t t0);
int counterDepth(); // open counter zones (tests)

inline bool on() { return g_on; }

#else

inline void init() {}
inline void siteTarget(int, uintptr_t) {}
inline void siteName(int, const char *) {}
inline void counterBegin(int, const char *, int64_t) {}
inline void counterEnd(int, int64_t) {}
inline void zoneBegin(int) {}
inline void zoneEnd() {}
inline void frameMark() {}
inline bool on() { return false; }

#endif

} // namespace dptracy
