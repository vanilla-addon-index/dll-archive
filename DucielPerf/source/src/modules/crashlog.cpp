// Crash report (crashlog, 1.0.1): Logs\ducielperf_crash.log. Text: crashlog_core.h.
//
// The game's crash handling is its top-level exception filter, 0x64DF80 (set by
// SetUnhandledExceptionFilter at 0x64DF70, called once at startup from 0x40212C; its
// only reference). It writes Errors\<date> Crash.txt (ERROR #132) and the minidump. A
// MinHook detour of that function writes ducielperf's report first, then calls the
// game's filter, so ERROR #132 and the minidump happen as before. Only a crash the game
// itself would report reaches it: exceptions handled by anyone (other DLLs' vectored
// handlers, __try blocks) never do, so nothing is written for them. The other DLLs'
// own handlers are not touched (no vectored handler, no SetUnhandledExceptionFilter).
//
// The report: ducielperf version and link time, exception code and address, the
// faulting module + offset, registers, the code bytes at EIP, the frame pointer chain
// and the return addresses found on the stack (module + offset each), the running Lua
// functions (source:line), the network journal's last 64 messages (netlog.cpp) and the
// module list. Crash-safe: static buffers only (no heap), no lock (the module list is
// read from the PEB, not through the loader), every read of memory that may be bad
// goes through ReadProcessMemory, which fails instead of faulting again. The file is
// appended to (ducielperf_crash.old.log past 1 MB). One report per process.
//
// Setting: crashlog (default 1, live). The stack overflow report of 0.9.64
// (Logs\ducielperf_crash.txt, netrec.cpp) is unchanged.
#include "crashlog.h"

#include <intrin.h>
#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "crashlog_core.h"

namespace crashlog {

namespace {

constexpr uintptr_t ADDR_CRASH_FILTER = 0x64DF80;
// push ebp; mov ebp,esp; push -1; push 0x80E620 (its SEH scope table)
const uint8_t k_filter_prologue[] = {0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x20, 0xE6, 0x80, 0x00};
constexpr uintptr_t LUA_STATE_PTR = 0x00CEEF74; // lua_State* of the game (as the freeze watchdog)
constexpr uint32_t NET_LINES = 64;
constexpr DWORD MAX_BYTES = 1u << 20;

typedef LONG(__stdcall *FilterFn)(EXCEPTION_POINTERS *);
FilterFn o_filter;

volatile bool g_on;
bool g_installed;
volatile LONG g_once;
wchar_t g_path[MAX_PATH], g_old[MAX_PATH];
uint32_t g_self_base;
uintptr_t g_lua_state_ptr;
const volatile DWORD *g_main_tid;
NetFn g_net;
char g_text[160 * 1024];
Modules g_mods;

bool readMem(uint32_t a, void *out, uint32_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (LPCVOID)(uintptr_t)a, out, n, &got) && got == n;
}

HANDLE openLog() {
    HANDLE f = CreateFileW(g_path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return f;
    LARGE_INTEGER size;
    if (GetFileSizeEx(f, &size) && size.QuadPart > MAX_BYTES) {
        CloseHandle(f);
        MoveFileExW(g_path, g_old, MOVEFILE_REPLACE_EXISTING);
        f = CreateFileW(g_path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    return f;
}

void writeCrashReport(EXCEPTION_POINTERS *e) {
    Env env;
    env.version = DP_VERSION;
    env.self_base = g_self_base;
    env.pid = GetCurrentProcessId();
    env.tid = GetCurrentThreadId();
    env.main_tid = g_main_tid ? *g_main_tid : 0;
    env.stack_hi = __readfsdword(0x04); // TEB StackBase
    env.stack_lo = __readfsdword(0x08); // TEB StackLimit
    env.lua_state_ptr = (uint32_t)g_lua_state_ptr;
    GetLocalTime(&env.local);
    env.net = g_net;
    env.net_n = NET_LINES;
    snapshotModules(g_mods, __readfsdword(0x30), &readMem);
    crashsafe::Text t(g_text, sizeof g_text - 32);
    writeReport(t, e->ExceptionRecord, e->ContextRecord, env, g_mods, &readMem);
    uint32_t n = t.n;
    if (t.full) {
        static const char cut[] = "\n(report cut: buffer full)\n";
        memcpy(g_text + n, cut, sizeof cut - 1);
        n += sizeof cut - 1;
    }
    HANDLE f = openLog();
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(f, g_text, n, &w, nullptr);
    CloseHandle(f);
}

LONG __stdcall filterDetour(EXCEPTION_POINTERS *e) {
    if (g_on && e && e->ExceptionRecord && e->ContextRecord && InterlockedExchange(&g_once, 1) == 0)
        writeCrashReport(e);
    return o_filter(e);
}

} // namespace

bool installAt(uintptr_t target, bool check, const volatile DWORD *main_tid, NetFn net, uintptr_t lua_state_ptr) {
    g_on = config_int("crashlog", 1) != 0;
    g_main_tid = main_tid;
    g_net = net;
    g_lua_state_ptr = lua_state_ptr;
    wchar_t dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, dir, MAX_PATH);
    wchar_t *slash = n && n < MAX_PATH ? wcsrchr(dir, L'\\') : nullptr;
    if (!slash || (size_t)(slash - dir) + 40 >= MAX_PATH) {
        LOG("crashlog: game folder path too long, no crash report");
        return false;
    }
    slash[1] = 0;
    _snwprintf(g_path, MAX_PATH, L"%lsLogs\\ducielperf_crash.log", dir);
    _snwprintf(g_old, MAX_PATH, L"%lsLogs\\ducielperf_crash.old.log", dir);
    HMODULE self = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)&filterDetour, &self))
        g_self_base = (uint32_t)(uintptr_t)self;
    if (check && memcmp((const void *)target, k_filter_prologue, sizeof k_filter_prologue) != 0) {
        LOG("crashlog: the game's crash filter at 0x%08X is not the expected code; no crash report",
            (unsigned)target);
        return false;
    }
    if (!hook(target, &filterDetour, &o_filter, "Crash filter (crashlog)")) return false;
    g_installed = true;
    LOG("crashlog: crash report %s (Logs\\ducielperf_crash.log, before the game's own)", g_on ? "on" : "off");
    return true;
}

bool install(const volatile DWORD *main_tid, NetFn net) {
    return installAt(ADDR_CRASH_FILTER, true, main_tid, net, LUA_STATE_PTR);
}

int on() { return g_on; }
bool setOn(int v) {
    g_on = v != 0;
    return g_installed || v == 0;
}
int installed() { return g_installed; }

} // namespace crashlog
