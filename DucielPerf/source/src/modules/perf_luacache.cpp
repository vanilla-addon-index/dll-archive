// Compiled Lua cache (0.9.53, setting luacache). Why and the format: luacache_core.h.
//
// Called from the luaL_loadbuffer detour (perf_loadtime.cpp, 0x6F5690) for
// chunks named "@<path>" of 32 KB or more, outside WTF\ (SavedVariables):
//
//   hit   <WoW>\_ducielperf_cache\lua\<key>.luac exists for this content and
//         name: the client loads that bytecode instead of compiling the text.
//         If it refuses it, the file is deleted and the text is compiled.
//   miss  the client compiles the text; its function is dumped, loaded back
//         and compared field by field with the compile; only then is the file
//         written (on a background thread). A refused or different reload
//         switches the cache off for the session and is logged.
//
// The client never loads bytecode by itself (luaD_protectedparser 0x6F6A00
// drops lua_load's binary flag). The f_parser detour (0x6F6A80,
// __fastcall(L, SParser *p), p+0xC = binary flag) sets the flag only while
// g_ours is set, around this file's own loads of a dump; any other chunk
// (addons' loadstring, RunScript) is still compiled as text.
//
// Files not used for 30 days are deleted when the game starts. The folder
// starts with '_' so the client's start-up file walk leaves it out (walkskip).
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "../core/core.h"
#include "../core/lua.h"
#include "luacache_core.h"
#include "perf.h"

namespace perf {

Switch g_sw_luacache;

namespace {

constexpr size_t MIN_SIZE = 32 * 1024;
constexpr int KEEP_DAYS = 30;

char g_dir[MAX_PATH]; // ...\_ducielperf_cache\lua\ (with the trailing backslash)
volatile LONG g_hits, g_stored, g_refused, g_failed;
bool g_disabled_logged;

constexpr uintptr_t ADDR_FPARSER = 0x6F6A80;
// push esi; mov esi,ecx; mov eax,[esi+0x10]; mov ecx,[eax+0x28]; push edi
const uint8_t k_fparser[] = {0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x10, 0x8B, 0x48, 0x28, 0x57};
typedef void(__fastcall *FParserFn)(void *L, uint8_t *p);
FParserFn o_fparser;
int g_ours; // main thread: inside loadOurs

void __fastcall fparserDetour(void *L, uint8_t *p) {
    if (g_ours && p) {
        int bin = 1;
        memcpy(p + 0xC, &bin, 4);
    }
    o_fparser(L, p);
}

// The client's loadbuffer on one of our dumps, with the binary flag allowed.
int loadOurs(void *L, const uint8_t *bc, size_t n, const char *name, LoadBufferFn orig) {
    g_ours++;
    int r = orig(L, (const char *)bc, (uint32_t)n, name);
    g_ours--;
    return r;
}

// --- Background writer ------------------------------------------------------------------
struct Job {
    char path[MAX_PATH];
    uint8_t *data; // header + bytecode (null: only refresh the file's time)
    size_t n;
    Job *next;
};
CRITICAL_SECTION g_cs;
Job *g_head, *g_tail;
HANDLE g_event;

void pruneOld() {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s*.luac", g_dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER n{{now.dwLowDateTime, now.dwHighDateTime}};
    const uint64_t keep = (uint64_t)KEEP_DAYS * 24 * 3600 * 10000000ull;
    int deleted = 0, kept = 0;
    uint64_t bytes = 0;
    do {
        ULARGE_INTEGER w{{fd.ftLastWriteTime.dwLowDateTime, fd.ftLastWriteTime.dwHighDateTime}};
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s%s", g_dir, fd.cFileName);
        if (n.QuadPart > w.QuadPart && n.QuadPart - w.QuadPart > keep) {
            if (DeleteFileA(p)) deleted++;
        } else {
            kept++;
            bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    LOG("luacache: %d files kept (%.1f MB), %d unused for %d days deleted", kept, bytes / 1048576.0, deleted,
        KEEP_DAYS);
}

void runJob(Job *j) {
    if (!j->data) { // refresh the time stamp: kept while used
        HANDLE f = CreateFileA(j->path, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            FILETIME now;
            GetSystemTimeAsFileTime(&now);
            SetFileTime(f, nullptr, nullptr, &now);
            CloseHandle(f);
        }
        return;
    }
    char tmp[MAX_PATH + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", j->path);
    HANDLE f = CreateFileA(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    bool ok = WriteFile(f, j->data, (DWORD)j->n, &w, nullptr) && w == j->n;
    CloseHandle(f);
    if (!ok || !MoveFileExA(tmp, j->path, MOVEFILE_REPLACE_EXISTING)) DeleteFileA(tmp);
}

DWORD WINAPI writerThread(void *) {
    CreateDirectoryA(g_dir, nullptr);
    pruneOld();
    for (;;) {
        WaitForSingleObject(g_event, INFINITE);
        for (;;) {
            EnterCriticalSection(&g_cs);
            Job *j = g_head;
            if (j) {
                g_head = j->next;
                if (!g_head) g_tail = nullptr;
            }
            LeaveCriticalSection(&g_cs);
            if (!j) break;
            runJob(j);
            free(j->data);
            free(j);
        }
    }
    return 0;
}

void queue(const char *path, uint8_t *data, size_t n) {
    Job *j = (Job *)calloc(1, sizeof(Job));
    if (!j) {
        free(data);
        return;
    }
    strncpy(j->path, path, MAX_PATH - 1);
    j->data = data;
    j->n = n;
    EnterCriticalSection(&g_cs);
    if (g_tail) g_tail->next = j;
    else g_head = j;
    g_tail = j;
    LeaveCriticalSection(&g_cs);
    SetEvent(g_event);
}

uint8_t *readFile(const char *path, size_t *n) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz;
    uint8_t *p = nullptr;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart < (256ll << 20)) {
        p = (uint8_t *)malloc((size_t)sz.QuadPart);
        DWORD r = 0;
        if (p && !(ReadFile(f, p, (DWORD)sz.QuadPart, &r, nullptr) && r == (DWORD)sz.QuadPart)) {
            free(p);
            p = nullptr;
        }
        *n = (size_t)sz.QuadPart;
    }
    CloseHandle(f);
    return p;
}

void disable(const char *why, const char *name) {
    g_sw_luacache.on = false;
    InterlockedIncrement(&g_failed);
    if (!g_disabled_logged) LOG("luacache: switched off for this session: %s (%s)", why, name);
    g_disabled_logged = true;
}

} // namespace

bool luaCacheConfigured() { return config_int("luacache", 1) != 0; }

void luaCacheInstalled() {
    DWORD n = GetModuleFileNameA(nullptr, g_dir, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(g_dir, '\\') : nullptr;
    if (!slash || (size_t)(slash - g_dir) + 48 >= MAX_PATH) return;
    strcpy(slash + 1, "_ducielperf_cache\\");
    CreateDirectoryA(g_dir, nullptr);
    strcat(g_dir, "lua\\");
    InitializeCriticalSection(&g_cs);
    g_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    HANDLE t = g_event ? CreateThread(nullptr, 0, &writerThread, nullptr, 0, nullptr) : nullptr;
    if (!t) return;
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(t);
    if (memcmp((const void *)ADDR_FPARSER, k_fparser, sizeof k_fparser) != 0) {
        LOG("perf: compiled Lua cache: f_parser 0x6F6A80 has unexpected bytes (another DLL?), cache off");
        return;
    }
    if (!hook(ADDR_FPARSER, &fparserDetour, &o_fparser, "f_parser")) return;
    g_sw_luacache.installed = true;
    g_sw_luacache.on = luaCacheConfigured();
}

void luaCacheTake(long *hits, long *stored, long *refused) {
    *hits = InterlockedExchange(&g_hits, 0);
    *stored = InterlockedExchange(&g_stored, 0);
    *refused = InterlockedExchange(&g_refused, 0) + InterlockedExchange(&g_failed, 0);
}

int luaCacheLoad(void *L, const char *buf, uint32_t size, const char *name, LoadBufferFn orig) {
    if (!g_sw_luacache.on || !luacache::cacheable(buf, size, name, MIN_SIZE)) return orig(L, buf, size, name);
    const uint64_t k = luacache::key(buf, size, name);
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s%016llx.luac", g_dir, (unsigned long long)k);

    size_t n = 0;
    if (uint8_t *file = readFile(path, &n)) {
        if (luacache::headerOk(file, n, k, size)) {
            const size_t h = sizeof(luacache::FileHeader);
            int r = loadOurs(L, file + h, n - h, name, orig);
            free(file);
            if (r == 0) {
                InterlockedIncrement(&g_hits);
                queue(path, nullptr, 0);
                return 0;
            }
            lua::settop((lua_State)L, -2); // the error message
            InterlockedIncrement(&g_refused);
            LOG("luacache: cached %s refused by the client, compiled again", name);
        } else {
            free(file);
        }
        DeleteFileA(path);
    }

    int r = orig(L, buf, size, name);
    if (r != 0) return r;
    const void *f = luacache::topProto(L);
    if (!f) return 0;
    luacache::Buf b;
    luacache::FileHeader fh{};
    b.put(&fh, sizeof fh); // filled in below
    if (!luacache::dump(f, b)) {
        b.release();
        InterlockedIncrement(&g_failed);
        return 0;
    }
    const size_t h = sizeof fh;
    int r2 = loadOurs(L, b.p + h, b.n - h, name, orig);
    if (r2 != 0) {
        const char *msg = lua::tostring((lua_State)L, -1);
        if (!g_disabled_logged) {
            LOG("luacache: the client's message: %s", msg ? msg : "(none)");
            char p[MAX_PATH];
            snprintf(p, sizeof p, "%srefused.luac", g_dir); // for analysis: what was refused
            queue(p, b.p, b.n);
            b.p = nullptr;
        }
        lua::settop((lua_State)L, -2);
        b.release();
        disable("the client refused its own compiled code", name);
        return 0;
    }
    bool same = luacache::sameProto(f, luacache::topProto(L));
    lua::settop((lua_State)L, -2); // the reloaded copy
    if (!same) {
        b.release();
        disable("reloading gave a different function", name);
        return 0;
    }
    luacache::makeHeader(fh, k, size, (uint32_t)(b.n - h));
    memcpy(b.p, &fh, h);
    InterlockedIncrement(&g_stored);
    queue(path, b.p, b.n); // the writer frees it
    return 0;
}

} // namespace perf
