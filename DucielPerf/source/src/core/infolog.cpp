// Session info log (0.9.26): Logs\ducielperf_info.log, so a player can send
// their Logs folder and nothing else needs to be asked. One block per game
// start, appended (several clients can share the file: each line carries the
// process id; the file is opened for each write). Renamed to
// ducielperf_info.old.log at 2 MB.
//
//   DLL load     header, ducielperf settings (saved / running / restart needed)
//   login screen game (WoW.exe, Config.wtf CVars), DLLs loaded in the game,
//                PC (Windows, CPU, RAM, GPU, screen) when info_pc is on;
//                built on a background thread and written in one piece
//                (0.9.45), so other lines may come before it
//   world entry  client build, character (name and realm only with
//                info_names), zone, group, every addon with its state and version
//   while playing  loading screens and their length, freezes the watchdog
//                reported, setting changes
//
// Settings: infolog (all of it), info_names, info_pc; all live, default on.
// The account name is never written, nor is a path outside the WoW folder
// (it could contain the Windows user name).
#include "infolog.h"

#include <intrin.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#define PSAPI_VERSION 2
#include <psapi.h>

#include "../modules/crashsafe_text.h"
#include "core.h"
#include "game.h"
#include "infolog_core.h"
#include "lua.h"
#include "settings.h"
#include "timing.h"

namespace infolog {
namespace {

CRITICAL_SECTION g_cs;
bool g_cs_ready;
int g_on = 1, g_names = 1, g_pc = 1;
char g_char[160]; // "Name of Realm" for freeze report headers (0.9.38), with info_names only
char g_dir[MAX_PATH];  // WoW folder with a trailing backslash
char g_path[MAX_PATH]; // Logs\ducielperf_info.log
bool g_glue_done, g_world_done;
DWORD g_pid;
HANDLE g_direct = INVALID_HANDLE_VALUE; // openDirect
// Loading screens (main thread).
bool g_loading;
DWORD g_load_start;
const char *g_load_kind = "loading screen";
// Login screen block (0.9.45): built on a background thread, then appended
// in one write. (Measured in game afterwards: about 1 ms; the login-screen
// freezes blamed on it were hook switching, fixed in 0.9.46.)
volatile DWORD g_block_tid;
char g_block[64 * 1024];
size_t g_block_len;

void appendRaw(const char *text, size_t n) {
    if (!g_path[0]) return;
    HANDLE f = CreateFileA(g_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w;
    WriteFile(f, text, (DWORD)n, &w, nullptr);
    CloseHandle(f);
}

// One line: "HH:MM:SS [pid] text".
void line(const char *fmt, ...) {
    char buf[2048];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(buf, sizeof buf, "%02u:%02u:%02u [%lu] ", t.wHour, t.wMinute, t.wSecond, (unsigned long)g_pid);
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(buf + n, sizeof buf - n - 2, fmt, ap);
    va_end(ap);
    if (m < 0) m = 0;
    n += m;
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    buf[n++] = '\n';
    if (GetCurrentThreadId() == g_block_tid) { // login screen block being built: keep it together
        if (g_block_len + n <= sizeof g_block) {
            memcpy(g_block + g_block_len, buf, (size_t)n);
            g_block_len += (size_t)n;
        }
        return;
    }
    if (g_cs_ready) EnterCriticalSection(&g_cs);
    appendRaw(buf, (size_t)n);
    if (g_cs_ready) LeaveCriticalSection(&g_cs);
}

// A long list in lines of up to ~200 characters: "<title>: a, b, c".
struct ListLine {
    char buf[1024];
    size_t len = 0;
    const char *title;
    int count = 0;
    explicit ListLine(const char *t) : title(t) {}
    void add(const char *item) {
        size_t n = strlen(item);
        if (len && len + n + 2 > 200) flush();
        if (!len) len = (size_t)snprintf(buf, sizeof buf, "%s: ", title);
        else if (len + 2 < sizeof buf) buf[len++] = ',', buf[len++] = ' ';
        if (len + n >= sizeof buf) n = sizeof buf - len - 1;
        memcpy(buf + len, item, n);
        len += n;
        buf[len] = 0;
        count++;
    }
    void flush() {
        if (len) line("%s", buf);
        len = 0;
    }
};

// --- Login screen block -------------------------------------------------------------

void writeGame() {
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExA(exe, GetFileExInfoStandard, &a)) {
        SYSTEMTIME st;
        FileTimeToSystemTime(&a.ftLastWriteTime, &st);
        line("game: %s, %lu bytes, modified %04u-%02u-%02u", shownPath(exe, g_dir), (unsigned long)a.nFileSizeLow,
             st.wYear, st.wMonth, st.wDay);
    }
    // Config.wtf: every CVar except the account (and the realm without info_names).
    char cfg[MAX_PATH];
    snprintf(cfg, sizeof cfg, "%sWTF\\Config.wtf", g_dir);
    FILE *f = fopen(cfg, "r");
    if (!f) {
        line("game: WTF\\Config.wtf not found");
        return;
    }
    ListLine l("Config.wtf");
    char ln[512], key[96], value[160], item[260];
    while (fgets(ln, sizeof ln, f)) {
        if (!parseCvarLine(ln, key, sizeof key, value, sizeof value) || !cvarAllowed(key, g_names)) continue;
        snprintf(item, sizeof item, "%s=%s", key, value);
        l.add(item);
    }
    fclose(f);
    l.flush();
}

void fileVersion(const char *path, char *out, size_t n) {
    out[0] = 0;
    DWORD h = 0, size = GetFileVersionInfoSizeA(path, &h);
    if (!size || size > 65536) return;
    static char data[65536];
    if (!GetFileVersionInfoA(path, 0, size, data)) return;
    VS_FIXEDFILEINFO *fi;
    UINT len;
    if (VerQueryValueA(data, "\\", (void **)&fi, &len) && fi && len >= sizeof *fi)
        snprintf(out, n, "%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS),
                 HIWORD(fi->dwFileVersionLS), LOWORD(fi->dwFileVersionLS));
}

void writeModules() {
    HMODULE mods[512];
    DWORD need = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &need)) return;
    int n = (int)(need / sizeof(HMODULE));
    if (n > 512) n = 512;
    char win[MAX_PATH];
    UINT wl = GetWindowsDirectoryA(win, MAX_PATH);
    int shown = 0, system = 0;
    for (int i = 0; i < n; i++) {
        char path[MAX_PATH];
        if (!GetModuleFileNameA(mods[i], path, MAX_PATH)) continue;
        if (wl && startsWithI(path, win)) { // Windows' own DLLs: counted only
            system++;
            continue;
        }
        MODULEINFO mi = {};
        K32GetModuleInformation(GetCurrentProcess(), mods[i], &mi, sizeof mi);
        char ver[48];
        fileVersion(path, ver, sizeof ver);
        WIN32_FILE_ATTRIBUTE_DATA a;
        char date[16] = "?";
        if (GetFileAttributesExA(path, GetFileExInfoStandard, &a)) {
            SYSTEMTIME st;
            FileTimeToSystemTime(&a.ftLastWriteTime, &st);
            snprintf(date, sizeof date, "%04u-%02u-%02u", st.wYear, st.wMonth, st.wDay);
        }
        line("dll: %s%s%s, %lu KB, %s", shownPath(path, g_dir), ver[0] ? " " : "", ver,
             (unsigned long)(mi.SizeOfImage / 1024), date);
        shown++;
    }
    line("dll: %d listed, %d more from the Windows folder", shown, system);
}

void writePc() {
    typedef LONG(WINAPI * RtlGetVersionFn)(OSVERSIONINFOW *);
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    OSVERSIONINFOW v = {sizeof v};
    if (RtlGetVersionFn f = nt ? (RtlGetVersionFn)GetProcAddress(nt, "RtlGetVersion") : nullptr) f(&v);
    typedef const char *(__cdecl * WineFn)();
    WineFn wine = nt ? (WineFn)GetProcAddress(nt, "wine_get_version") : nullptr;
    line("pc: Windows %lu.%lu build %lu%s%s", v.dwMajorVersion, v.dwMinorVersion, v.dwBuildNumber,
         wine ? ", Wine " : "", wine ? wine() : "");
    int r[4];
    char brand[49] = {};
    __cpuid(r, 0x80000000);
    if ((unsigned)r[0] >= 0x80000004) {
        for (int i = 0; i < 3; i++) {
            __cpuid(r, 0x80000002 + i);
            memcpy(brand + 16 * i, r, 16);
        }
    }
    const char *b = brand;
    while (*b == ' ') b++;
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    MEMORYSTATUSEX ms = {sizeof ms};
    GlobalMemoryStatusEx(&ms);
    line("pc: CPU %s, %lu logical cores; RAM %.1f GB (%.1f GB free)", *b ? b : "?",
         (unsigned long)si.dwNumberOfProcessors, ms.ullTotalPhys / 1073741824.0, ms.ullAvailPhys / 1073741824.0);
    DISPLAY_DEVICEA dd = {sizeof dd};
    for (DWORD i = 0; EnumDisplayDevicesA(nullptr, i, &dd, 0); i++) {
        if (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) {
            DEVMODEA dm = {};
            dm.dmSize = sizeof dm;
            EnumDisplaySettingsA(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm);
            line("pc: GPU %s; screen %lux%lu at %lu Hz", dd.DeviceString, dm.dmPelsWidth, dm.dmPelsHeight,
                 dm.dmDisplayFrequency);
            break;
        }
        dd.cb = sizeof dd;
    }
}

// --- World entry block ---------------------------------------------------------------

// Calls global `fn` with up to two arguments; leaves `nres` results on the
// stack (true) or nothing (false: missing function or Lua error).
bool call(lua_State L, const char *fn, int nres, const char *s1 = nullptr, double n1 = -1, const char *s2 = nullptr) {
    lua::getglobal(L, fn);
    if (lua::type(L, -1) != 6 /* function */) {
        lua::pop(L, 1);
        return false;
    }
    int nargs = 0;
    if (s1) lua::pushstring(L, s1), nargs++;
    else if (n1 >= 0) lua::pushnumber(L, n1), nargs++;
    if (s2) lua::pushstring(L, s2), nargs++;
    if (lua::pcall(L, nargs, nres, 0) != 0) {
        lua::pop(L, 1); // the error message
        return false;
    }
    return true;
}

// The string (or number) at index i, copied; "" for nil.
void str(lua_State L, int i, char *out, size_t n) {
    out[0] = 0;
    if (lua::type(L, i) == lua::TNIL) return;
    const char *s = lua::tostring(L, i);
    if (s) snprintf(out, n, "%s", s);
}

void writeWorld() {
    lua_State L = lua::getContext();
    if (!L) return;
    int top = lua::gettop(L);
    char a[128], b[128], c[128], d[128];
    if (call(L, "GetBuildInfo", 3)) {
        str(L, -3, a, sizeof a), str(L, -2, b, sizeof b), str(L, -1, c, sizeof c);
        lua::pop(L, 3);
        line("client: %s build %s (%s)", a, b, c);
    }
    char who[300] = "";
    if (g_names && call(L, "UnitName", 1, "player")) {
        str(L, -1, a, sizeof a);
        lua::pop(L, 1);
        b[0] = 0;
        if (call(L, "GetRealmName", 1)) str(L, -1, b, sizeof b), lua::pop(L, 1);
        snprintf(who, sizeof who, "%s of %s, ", a, b);
        snprintf(g_char, sizeof g_char, "%s of %s", a, b);
    }
    a[0] = b[0] = c[0] = d[0] = 0;
    if (call(L, "UnitRace", 1, "player")) str(L, -1, a, sizeof a), lua::pop(L, 1);
    if (call(L, "UnitClass", 1, "player")) str(L, -1, b, sizeof b), lua::pop(L, 1);
    if (call(L, "UnitLevel", 1, "player")) str(L, -1, c, sizeof c), lua::pop(L, 1);
    if (call(L, "GetRealZoneText", 1)) str(L, -1, d, sizeof d), lua::pop(L, 1);
    int raid = 0, party = 0;
    if (call(L, "GetNumRaidMembers", 1)) raid = (int)lua::tonumber(L, -1), lua::pop(L, 1);
    if (call(L, "GetNumPartyMembers", 1)) party = (int)lua::tonumber(L, -1), lua::pop(L, 1);
    line("character: %slevel %s %s %s, in %s, %s", who, c, a, b, d,
         raid ? "in a raid" : party ? "in a party" : "not in a group");
    if (raid) line("character: raid of %d", raid);
    else if (party) line("character: party of %d", party + 1);

    int n = 0;
    if (call(L, "GetNumAddOns", 1)) n = (int)lua::tonumber(L, -1), lua::pop(L, 1);
    ListLine loaded("addons loaded"), enabled("addons enabled, not loaded"), off("addons disabled");
    for (int i = 1; i <= n && i <= 1000; i++) {
        char name[96], reason[64] = "", ver[48] = "", item[200];
        if (!call(L, "GetAddOnInfo", 6, nullptr, i)) continue;
        str(L, -6, name, sizeof name);
        bool en = lua::type(L, -3) != lua::TNIL && lua::toboolean(L, -3);
        str(L, -1, reason, sizeof reason);
        lua::pop(L, 6);
        bool isLoaded = false;
        if (call(L, "IsAddOnLoaded", 1, nullptr, i)) isLoaded = lua::type(L, -1) != lua::TNIL && lua::toboolean(L, -1), lua::pop(L, 1);
        if (call(L, "GetAddOnMetadata", 1, nullptr, i, "Version")) str(L, -1, ver, sizeof ver), lua::pop(L, 1);
        snprintf(item, sizeof item, "%s%s%s", name, ver[0] ? " " : "", ver);
        if (isLoaded) loaded.add(item);
        else if (en) {
            if (reason[0]) snprintf(item + strlen(item), sizeof item - strlen(item), " (%s)", reason);
            enabled.add(item);
        } else
            off.add(item);
    }
    int nl = loaded.count, ne = enabled.count, no = off.count;
    loaded.flush();
    enabled.flush();
    off.flush();
    line("addons: %d installed, %d loaded, %d enabled but not loaded, %d disabled", n, nl, ne, no);
    lua::settop(L, top);
}

} // namespace

void startup() {
    if (!g_cs_ready) {
        InitializeCriticalSection(&g_cs);
        g_cs_ready = true;
    }
    g_pid = GetCurrentProcessId();
    g_on = config_int("infolog", 1) != 0;
    g_names = config_int("info_names", 1) != 0;
    g_pc = config_int("info_pc", 1) != 0;
    DWORD n = GetModuleFileNameA(nullptr, g_dir, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(g_dir, '\\') : nullptr;
    if (!slash || (size_t)(slash - g_dir) + 40 >= MAX_PATH) {
        g_dir[0] = 0;
        return;
    }
    slash[1] = 0;
    snprintf(g_path, sizeof g_path, "%sLogs\\ducielperf_info.log", g_dir);
    if (!g_on) return;
    // Keep it small: start over (keeping one old file) past 2 MB.
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExA(g_path, GetFileExInfoStandard, &a) && (a.nFileSizeHigh || a.nFileSizeLow > (2u << 20))) {
        char old[MAX_PATH];
        snprintf(old, sizeof old, "%sLogs\\ducielperf_info.old.log", g_dir);
        MoveFileExA(g_path, old, MOVEFILE_REPLACE_EXISTING);
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    char head[160];
    int hn = snprintf(head, sizeof head, "\n===== %04u-%02u-%02u %02u:%02u:%02u  ducielperf %s, game started (process %lu)\n",
                      t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, DP_VERSION, (unsigned long)g_pid);
    appendRaw(head, (size_t)hn);
    ListLine l("settings");
    settings_forEach([](const char *key, int value, int saved, bool available, bool pending, void *ctx) {
        char item[96];
        if (!available) snprintf(item, sizeof item, "%s=%d (unavailable)", key, saved);
        else if (pending) snprintf(item, sizeof item, "%s=%d (saved %d, restart needed)", key, value, saved);
        else snprintf(item, sizeof item, "%s=%d", key, value);
        ((ListLine *)ctx)->add(item);
    }, &l);
    l.flush();
}

namespace {
DWORD WINAPI glueBlockThread(void *) {
    const int64_t t0 = timing::now();
    g_block_len = 0;
    g_block_tid = GetCurrentThreadId();
    writeGame();
    writeModules();
    if (g_pc) writePc();
    else line("pc: not written (info_pc 0)");
    g_block_tid = 0;
    const double block_ms = timing::msSince(t0);
    if (g_cs_ready) EnterCriticalSection(&g_cs);
    appendRaw(g_block, g_block_len);
    if (g_cs_ready) LeaveCriticalSection(&g_cs);
    LOG("infolog: login screen block written in %.0f ms (background thread)",
        block_ms);
    return 0;
}
} // namespace

void onGlue() {
    if (!g_on || g_glue_done) return;
    g_glue_done = true;
    // Off the main thread: listing the DLLs with their versions is slow.
    HANDLE t = CreateThread(nullptr, 0, &glueBlockThread, nullptr, CREATE_SUSPENDED, nullptr);
    if (!t) {
        glueBlockThread(nullptr); // no thread: as before, on the main thread
        return;
    }
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    ResumeThread(t);
    CloseHandle(t);
}

void onNewLuaState(bool reload) {
    g_world_done = false;
    if (!g_on) return;
    g_loading = true;
    g_load_start = GetTickCount();
    g_load_kind = reload ? "UI load (login or /reload)" : "UI load";
}

void onSceneEnd() {
    if (!g_on) return;
    bool world = wow::isInGame();
    if (!world) {
        if (!g_loading) {
            g_loading = true;
            g_load_start = GetTickCount();
            g_load_kind = "loading screen";
        }
        return;
    }
    if (g_loading) {
        g_loading = false;
        line("%s: %.1f s", g_load_kind, (GetTickCount() - g_load_start) / 1000.0);
    }
    if (!g_world_done) {
        g_world_done = true;
        writeWorld();
    }
}

void event(const char *fmt, ...) {
    if (!g_on || !g_path[0]) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    line("%s", buf);
}

void openDirect() {
    if (g_direct == INVALID_HANDLE_VALUE && g_on && g_path[0])
        g_direct = CreateFileA(g_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void direct(const char *text) {
    if (!g_on || g_direct == INVALID_HANDLE_VALUE) return;
    char buf[400];
    SYSTEMTIME t;
    GetLocalTime(&t);
    crashsafe::Text o(buf, sizeof buf - 1);
    o.f("%02u:%02u:%02u [%lu] %s", t.wHour, t.wMinute, t.wSecond, (unsigned long)GetCurrentProcessId(), text);
    buf[o.n++] = '\n';
    DWORD w;
    WriteFile(g_direct, buf, o.n, &w, nullptr);
    FlushFileBuffers(g_direct);
}

int on() { return g_on; }
const char *characterName() { return g_names ? g_char : ""; }
int names() { return g_names; }
int pc() { return g_pc; }
void setOn(bool v) {
    if (v && !g_on) {
        g_on = 1;
        line("info log switched on");
        return;
    }
    if (!v && g_on) line("info log switched off");
    g_on = v;
}
void setNames(bool v) { g_names = v; }
void setPc(bool v) { g_pc = v; }

} // namespace infolog
