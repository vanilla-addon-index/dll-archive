// Timing and thread helpers shared by the modules: QueryPerformanceCounter ticks,
// the counter frequency read once, and the current thread id read inline.
#pragma once

#include <stdint.h>
#include <windows.h>
#if defined(__i386__) || defined(_M_IX86)
#include <intrin.h>
#endif

namespace timing {

inline int64_t now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

// QueryPerformanceCounter ticks per second (fixed at boot), read once.
inline int64_t freq() {
    static int64_t f; // a race only stores the same value twice
    if (!f) {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        f = q.QuadPart > 0 ? q.QuadPart : 1;
    }
    return f;
}

inline double ms(int64_t ticks) { return (double)ticks * 1000.0 / (double)freq(); }
inline double msSince(int64_t t0) { return ms(now() - t0); }

// GetCurrentThreadId without the call: on x86 the thread id is in the TEB at
// fs:[0x24] (ClientId.UniqueThread), which is all GetCurrentThreadId reads.
// Used by detours that run only on one thread and check it on every call.
inline DWORD threadId() {
#if defined(__i386__) || defined(_M_IX86)
    return (DWORD)__readfsdword(0x24);
#else
    return GetCurrentThreadId();
#endif
}

} // namespace timing
