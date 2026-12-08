// Shadow calls, DLL side. Why and how: shadowcall.h, shadowcall_core.h, docs/shadowcall.md.
#include "shadowcall.h"

#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "core.h"
#include "lua.h"

namespace shadow {

namespace {

struct Entry {
    TargetBase *t;
    const char *key;
    uintptr_t addr;
    void *detour;
    void **orig;
};
constexpr int MAX_TARGETS = 32;
Entry g_targets[MAX_TARGETS];
int g_ntargets;
constexpr uint32_t SCRATCH_BYTES = 64 * 1024; // 3 copies of up to ~21 KB of declared memory per call

const char *const k_mode_names[3] = {"off", "on", "check"};

// --- Logs\ducielperf_diff.log -------------------------------------------------------------
HANDLE g_diff = INVALID_HANDLE_VALUE;
bool g_diff_tried;
CRITICAL_SECTION g_diff_cs;

void diffOpen() {
    g_diff_tried = true;
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    char *slash = strrchr(path, '\\');
    if (!slash) return;
    slash[1] = 0;
    if (strlen(path) + 40 >= MAX_PATH) return;
    strcat(path, "Logs");
    CreateDirectoryA(path, NULL);
    strcat(path, "\\ducielperf_diff.log");
    g_diff = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_diff == INVALID_HANDLE_VALUE) {
        LOG("shadow: cannot create Logs\\ducielperf_diff.log (error %lu)", GetLastError());
        return;
    }
    char head[128];
    int m = snprintf(head, sizeof head, "ducielperf %s diff check log\r\n", DP_VERSION);
    DWORD w;
    WriteFile(g_diff, head, (DWORD)m, &w, NULL);
}

// Lines end in CRLF; the first one gets the time.
void diffWrite(void *, const char *text) {
    EnterCriticalSection(&g_diff_cs);
    if (!g_diff_tried) diffOpen();
    if (g_diff != INVALID_HANDLE_VALUE) {
        char buf[10240];
        SYSTEMTIME t;
        GetLocalTime(&t);
        int n = snprintf(buf, sizeof buf, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        for (const char *p = text; *p && n < (int)sizeof buf - 2; p++) {
            if (*p == '\n') buf[n++] = '\r';
            buf[n++] = *p;
        }
        DWORD w;
        WriteFile(g_diff, buf, (DWORD)n, &w, NULL);
    }
    LeaveCriticalSection(&g_diff_cs);
}

void summaryLine(const TargetBase &t, char *buf, size_t cap) {
    const Stats &s = t.st;
    snprintf(buf, cap,
             "%s (%s): %llu calls seen, %u checked: %u bit-exact, %u within tolerance, %u MISMATCHING (%u values, "
             "%u logged); worst %u ulps, |d| %.3g; skipped %u busy, %u too large, %u too many regions; x87 CW "
             "0x%04X (%s, %s), %u changes, MXCSR 0x%04X",
             t.name, k_mode_names[t.mode < 3 ? t.mode : 0], (unsigned long long)s.seen, s.checked, s.bitexact,
             s.within, s.mismatches, s.values_differ, s.logged, s.worst_ulps, s.worst_abs, s.skipped_busy,
             s.skipped_size, s.skipped_regions, s.cw_first, cwPrecision(s.cw_first), cwRounding(s.cw_first),
             s.cw_changes, s.mxcsr_first);
}

Entry *find(const char *key) {
    for (int i = 0; i < g_ntargets; i++)
        if (_stricmp(g_targets[i].key, key) == 0) return &g_targets[i];
    return nullptr;
}

bool ensureScratch(TargetBase &t) {
    if (t.scratch) return true;
    t.scratch = (uint8_t *)VirtualAlloc(NULL, SCRATCH_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    t.scratch_cap = t.scratch ? SCRATCH_BYTES : 0;
    return t.scratch != nullptr;
}

// --- Lua --------------------------------------------------------------------------------------
int parseMode(lua_State L, int i) {
    int ty = lua::type(L, i);
    if (ty == lua::TNUMBER) {
        int m = (int)lua::tonumber(L, i);
        return m >= 0 && m <= 2 ? m : -1;
    }
    if (ty == lua::TBOOLEAN) return lua::toboolean(L, i) ? CHECK : OFF;
    if (ty == lua::TSTRING) {
        const char *s = lua::tostring(L, i);
        for (int m = 0; m < 3; m++)
            if (_stricmp(s, k_mode_names[m]) == 0) return m;
    }
    return -1;
}

int __fastcall luaDiffCheck(lua_State L) {
    if (lua::gettop(L) == 0 || lua::type(L, 1) != lua::TSTRING) {
        logSummary("asked");
        lua::pushnumber(L, g_ntargets);
        return 1;
    }
    Entry *e = find(lua::tostring(L, 1));
    if (!e) {
        lua::pushnil(L);
        return 1;
    }
    if (lua::gettop(L) >= 2) {
        int m = parseMode(L, 2);
        if (m >= 0) setMode(*e->t, (Mode)m);
    }
    lua::settop(L, 0);
    lua::newtable(L);
    const Stats &s = e->t->st;
    lua::setField(L, 1, "mode", k_mode_names[e->t->mode < 3 ? e->t->mode : 0]);
    lua::setField(L, 1, "every", e->t->every);
    lua::setField(L, 1, "seen", (double)s.seen);
    lua::setField(L, 1, "checked", s.checked);
    lua::setField(L, 1, "bitexact", s.bitexact);
    lua::setField(L, 1, "within", s.within);
    lua::setField(L, 1, "mismatches", s.mismatches);
    lua::setField(L, 1, "valuesDiffer", s.values_differ);
    lua::setField(L, 1, "logged", s.logged);
    lua::setField(L, 1, "skipped", s.skipped_busy + s.skipped_size + s.skipped_regions);
    lua::setField(L, 1, "worstUlps", s.worst_ulps);
    lua::setField(L, 1, "worstAbs", s.worst_abs);
    lua::setField(L, 1, "fpuControlWord", s.cw_first);
    return 1;
}

} // namespace

Sink diffLog() { return Sink{&diffWrite, nullptr}; }

bool add(TargetBase &t, const char *key, uintptr_t addr, void *detour, void **orig) {
    static bool cs_init;
    if (!cs_init) InitializeCriticalSection(&g_diff_cs), cs_init = true;
    if (g_ntargets == MAX_TARGETS) return false;
    char k[64];
    snprintf(k, sizeof k, "shadow_%s", key);
    int mode = config_int(k, 0);
    if (mode < 0 || mode > 2) mode = 0;
    setEvery(t, (uint32_t)config_int("diffcheck_every", 64));
    t.log_max = (uint32_t)config_int("diffcheck_log", 8);
    t.sink = diffLog();
    t.mode = OFF;
    g_targets[g_ntargets++] = {&t, key, addr, detour, orig};
    if (mode == OFF) return true; // no hook until DucielPerf_DiffCheck switches it on
    if (mode == CHECK && !ensureScratch(t)) mode = OFF;
    if (mode != OFF && !hook_create(addr, detour, orig, t.name)) return false;
    t.mode = (uint8_t)mode;
    LOG("shadow: %s at 0x%06X: %s%s", t.name, (unsigned)addr, k_mode_names[mode],
        mode == CHECK ? " (both run every Nth call, diffs in Logs\\ducielperf_diff.log)" : "");
    return true;
}

bool setMode(TargetBase &t, Mode m) {
    Entry *e = nullptr;
    for (int i = 0; i < g_ntargets; i++)
        if (g_targets[i].t == &t) e = &g_targets[i];
    if (!e || m > CHECK) return false;
    if (m == t.mode) return true;
    if (m == CHECK && !ensureScratch(t)) return false;
    if (t.mode == CHECK) {
        char line[512];
        summaryLine(t, line, sizeof line);
        LOG("shadow: %s", line);
        char text[600];
        snprintf(text, sizeof text, "totals (check mode off): %s\n", line);
        diffWrite(nullptr, text);
    }
    if (m == OFF) {
        t.mode = OFF; // calls already in the detour go to the client's function
        hook_set_enabled(e->addr, e->detour, e->orig, false, t.name);
    } else {
        if (m == CHECK) t.countdown = t.every;
        t.mode = (uint8_t)m; // set first: the detour must never see a stale ON/CHECK
        if (!hook_set_enabled(e->addr, e->detour, e->orig, true, t.name)) {
            t.mode = OFF;
            return false;
        }
    }
    LOG("shadow: %s %s", t.name, k_mode_names[m]);
    return true;
}

void logSummary(const char *why) {
    for (int i = 0; i < g_ntargets; i++) {
        const TargetBase &t = *g_targets[i].t;
        if (!t.st.seen) continue;
        char line[512];
        summaryLine(t, line, sizeof line);
        LOG("shadow (%s): %s", why, line);
        char text[600];
        snprintf(text, sizeof text, "totals (%s): %s\n", why, line);
        diffWrite(nullptr, text);
    }
}

void onNewLuaState() {
    logSummary("new Lua state");
    shadowtargets::logStats("new Lua state");
}

void onSceneEnd() {
    static bool logged;
    if (logged) return;
    logged = true;
    Fpu f = readFpu();
    LOG("fpu: main thread at the first frame: x87 control word 0x%04X (%s precision, round %s, exceptions masked "
        "0x%02X), MXCSR 0x%04X%s",
        f.cw, cwPrecision(f.cw), cwRounding(f.cw), f.cw & 0x3F, f.mxcsr,
        (f.mxcsr & 0x8040) ? " (FTZ/DAZ set)" : "");
}

void registerLua() { lua::registerFunction("DucielPerf_DiffCheck", &luaDiffCheck); }

} // namespace shadow
