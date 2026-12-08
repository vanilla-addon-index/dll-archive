// capianim.cpp (docs/hook-map.md section 7): ClassicAPI's animation-group update, counted
// read-only (capi_count=1). Measuring only: compiled in diag builds (./build.sh diag,
// DP_DIAG); other builds get the empty stand-ins below.
#pragma once

#include <stdint.h>

namespace capianim {
#ifdef DP_DIAG
void install();
bool on();
void onFrame(uint32_t frame);
void onFrameEnd();
void registerLua();   // DucielPerf_Clock, DucielPerf_FuncSource, DucielPerf_CbTimeOn
void resetCbTime();   // calls DucielPerf_CbTimeReset() (benchmark window start)
void flushCbTime();   // calls DucielPerf_CbTimeFlush() (benchmark window end)
#else
inline void install() {}
inline bool on() { return false; }
inline void onFrame(uint32_t) {}
inline void onFrameEnd() {}
inline void registerLua() {}
inline void resetCbTime() {}
inline void flushCbTime() {}
#endif
} // namespace capianim
