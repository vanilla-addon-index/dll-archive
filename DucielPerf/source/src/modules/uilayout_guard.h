// Only one layout queue fix per process: ducielperf.dll's `layoutqueue` part
// or the standalone uilayoutfix.dll (its source was removed in 1.0; old copies
// may still be installed), whichever loads first (dlls.txt order is
// not guaranteed). Two named mutexes, both per process id:
//   Local\uilayoutfix_<pid>             held by whichever fix is active (also
//                                       what uilayoutfix.dll 0.1.0/0.1.1 check)
//   Local\ducielperf_layoutqueue_<pid>  held by ducielperf.dll only
#pragma once

#include <stdio.h>
#include <windows.h>

namespace uilayout {

inline HANDLE createMutex(const char *prefix, bool *existed) {
    char name[96];
    snprintf(name, sizeof name, "Local\\%s_%lu", prefix, GetCurrentProcessId());
    HANDLE m = CreateMutexA(nullptr, TRUE, name);
    *existed = m && GetLastError() == ERROR_ALREADY_EXISTS;
    return m;
}

inline void closeMutex(HANDLE &m) {
    if (!m) return;
    ReleaseMutex(m); // fails harmlessly when another handle owns it
    CloseHandle(m);
    m = nullptr;
}

enum Claim { CLAIM_OK, CLAIM_DUCIELPERF, CLAIM_UILAYOUTFIX, CLAIM_ERROR };

// ducielperf.dll: CLAIM_OK (both mutexes held in m[0], m[1]) or
// CLAIM_UILAYOUTFIX (uilayoutfix.dll loaded first: nothing held).
inline Claim claimForDucielperf(HANDLE m[2]) {
    bool existed;
    m[0] = createMutex("uilayoutfix", &existed);
    if (!m[0]) return CLAIM_ERROR;
    if (existed) {
        CloseHandle(m[0]);
        m[0] = nullptr;
        return CLAIM_UILAYOUTFIX;
    }
    m[1] = createMutex("ducielperf_layoutqueue", &existed);
    return CLAIM_OK;
}

// uilayoutfix.dll: CLAIM_OK (its mutex held in *m), CLAIM_DUCIELPERF
// (ducielperf.dll's layoutqueue is active) or CLAIM_UILAYOUTFIX (another
// uilayoutfix.dll copy is loaded).
inline Claim claimForUilayoutfix(HANDLE *m) {
    *m = nullptr;
    char name[96];
    snprintf(name, sizeof name, "Local\\ducielperf_layoutqueue_%lu", GetCurrentProcessId());
    HANDLE dp = OpenMutexA(SYNCHRONIZE, FALSE, name);
    if (dp) {
        CloseHandle(dp);
        return CLAIM_DUCIELPERF;
    }
    bool existed;
    HANDLE h = createMutex("uilayoutfix", &existed);
    if (!h) return CLAIM_ERROR;
    if (existed) {
        CloseHandle(h);
        return CLAIM_UILAYOUTFIX;
    }
    *m = h;
    return CLAIM_OK;
}

} // namespace uilayout
