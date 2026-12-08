// Replay sandbox (1.0, setting replay_sandbox, on).
//
// A replay feeds the recorded raid to the client, and the addons log it as if it were
// played: ChronicleCompanion appended every benchmark run of a fight to the real raid
// log of that date (CustomData\Chronicle_<char>_<zone>_<date>.txt, past 1 GB of
// repeated lines), PerfLog started a new CustomData\PerfLog_*.log per game, MessageBox
// rewrote its crash save. They write through nampower's WriteCustomFile (std::ofstream,
// so the CRT's CreateFileW), ReadCustomFile and CustomFileExists, and SuperWoW /
// nampower's ExportFile into Imports\; the game's combat and chat logs go to Logs\.
//
// While a replay runs (netrec::replaying(), and the whole game when netplay=1 at
// startup: a benchmark session), the Win32 file functions under all of these (detoured
// in KernelBase, where kernel32 and the CRT both end) map those paths to
// <WoW>\Replays\Sandbox\<same relative path> (rules: replaysandbox_core.h):
//   - an open that can write (or create, truncate, append, delete) goes to the sandbox;
//     its folders are created there. Append mode starts a new file: nothing is copied.
//   - a read-only open, an attributes query, takes the sandbox's file when it has one,
//     else reads the real file (an addon still sees its own config; nothing is written).
//   - delete removes the sandbox's copy only; move and create-directory stay inside it.
// The sandbox is emptied when it turns on (the first such call after it): once per
// benchmark game, at each watch replay. Live play: one flag test per call, nothing else.
// Each file redirected is named once in ducielperf.log.
#include "replaysandbox.h"

#include <stdint.h>
#include <stdio.h>
#include <windows.h>

#include "../core/core.h"
#include "replaysandbox_core.h"

namespace replaysandbox {

namespace {

using namespace rsandbox;

constexpr DWORD BUF = 520; // wide characters: twice MAX_PATH

typedef HANDLE(WINAPI *CreateFileWFn)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef HANDLE(WINAPI *CreateFileAFn)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef DWORD(WINAPI *GetAttrWFn)(LPCWSTR);
typedef DWORD(WINAPI *GetAttrAFn)(LPCSTR);
typedef BOOL(WINAPI *GetAttrExWFn)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
typedef BOOL(WINAPI *GetAttrExAFn)(LPCSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
typedef BOOL(WINAPI *DeleteWFn)(LPCWSTR);
typedef BOOL(WINAPI *DeleteAFn)(LPCSTR);
typedef BOOL(WINAPI *MoveExWFn)(LPCWSTR, LPCWSTR, DWORD);
typedef BOOL(WINAPI *MoveExAFn)(LPCSTR, LPCSTR, DWORD);
typedef BOOL(WINAPI *MoveWFn)(LPCWSTR, LPCWSTR);
typedef BOOL(WINAPI *MoveAFn)(LPCSTR, LPCSTR);
typedef BOOL(WINAPI *CreateDirWFn)(LPCWSTR, LPSECURITY_ATTRIBUTES);
typedef BOOL(WINAPI *CreateDirAFn)(LPCSTR, LPSECURITY_ATTRIBUTES);

// The originals: MinHook's trampolines, or the function itself when its hook was not made.
CreateFileWFn o_CreateFileW;
CreateFileAFn o_CreateFileA;
GetAttrWFn o_GetAttrW;
GetAttrAFn o_GetAttrA;
GetAttrExWFn o_GetAttrExW;
GetAttrExAFn o_GetAttrExA;
DeleteWFn o_DeleteW;
DeleteAFn o_DeleteA;
MoveExWFn o_MoveExW;
MoveExAFn o_MoveExA;
MoveWFn o_MoveW;
MoveAFn o_MoveA;
CreateDirWFn o_CreateDirW;
CreateDirAFn o_CreateDirA;

bool g_installed;
volatile LONG g_bench;     // netplay=1 at startup: the whole game
volatile LONG g_replaying; // a replay runs
volatile LONG g_clear_pending;
wchar_t g_game[MAX_PATH]; // WoW folder, trailing backslash
wchar_t g_root[MAX_PATH]; // <WoW>\Replays\Sandbox\ (trailing backslash)
CRITICAL_SECTION g_cs;
constexpr int SEEN = 64;
uint32_t g_seen[SEEN];
int g_seen_n;
volatile LONG g_files; // distinct files redirected since the last emptying

inline bool isActive() { return g_bench | g_replaying; }

void toUtf8(const wchar_t *w, char *out, int cap) {
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, nullptr, nullptr)) snprintf(out, cap, "?");
}

bool existsW(const wchar_t *p) { return o_GetAttrW(p) != INVALID_FILE_ATTRIBUTES; }

// Every folder of p (a file or folder path inside the sandbox) up to its parent.
void ensureParents(wchar_t *p) {
    size_t start = (p[0] == L'\\' && p[1] == L'\\') ? 7 : 3; // after "\\?\D:\" or "D:\"
    for (size_t i = start; p[i]; i++) {
        if (p[i] != L'\\') continue;
        p[i] = 0;
        if (!existsW(p)) o_CreateDirW(p, nullptr);
        p[i] = L'\\';
    }
}

// Removes what dir holds (dir: BUF characters, ends with a backslash, length len).
// Links and junctions are removed, never followed.
void emptyDir(wchar_t *dir, size_t len, unsigned &files, uint64_t &bytes) {
    if (len + 2 >= BUF) return;
    dir[len] = L'*', dir[len + 1] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(dir, FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    dir[len] = 0;
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const wchar_t *n = fd.cFileName;
        if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0))) continue;
        size_t nl = wcslen(n);
        if (len + nl + 2 >= BUF) continue;
        memcpy(dir + len, n, (nl + 1) * sizeof(wchar_t));
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(dir, FILE_ATTRIBUTE_NORMAL);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                dir[len + nl] = L'\\', dir[len + nl + 1] = 0;
                emptyDir(dir, len + nl + 1, files, bytes);
                dir[len + nl] = 0;
            }
            RemoveDirectoryW(dir);
        } else if (o_DeleteW(dir)) {
            files++;
            bytes += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        }
        dir[len] = 0;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// The first redirected call after the sandbox turned on empties it.
void prepare() {
    if (!g_clear_pending) return;
    EnterCriticalSection(&g_cs);
    if (g_clear_pending) {
        wchar_t dir[BUF];
        size_t len = wcslen(g_root);
        memcpy(dir, g_root, (len + 1) * sizeof(wchar_t));
        unsigned files = 0;
        uint64_t bytes = 0;
        emptyDir(dir, len, files, bytes);
        ensureParents(dir); // Replays\Sandbox\ itself
        g_seen_n = 0;
        g_files = 0;
        g_clear_pending = 0;
        if (files) LOG("replay sandbox: Replays\\Sandbox\\ emptied (%u files, %.1f MB of the previous replay)", files,
                       bytes / 1048576.0);
    }
    LeaveCriticalSection(&g_cs);
}

struct Mapped {
    wchar_t full[BUF]; // the real path (GetFullPathNameW)
    wchar_t sb[BUF];   // its place in the sandbox
    const wchar_t *rel;
};

// A path under the redirected folders while the sandbox is on: m filled, true.
bool mapW(const wchar_t *name, Mapped &m) {
    if (!name || !isActive()) return false;
    DWORD n = GetFullPathNameW(name, BUF, m.full, nullptr);
    if (n == 0 || n >= BUF) return false;
    if (classify(m.full, g_game, &m.rel) == NONE) return false;
    bool longform = stripLongPrefix(m.full) != m.full;
    size_t pre = longform ? 4 : 0;
    if (longform) memcpy(m.sb, L"\\\\?\\", 4 * sizeof(wchar_t));
    if (!join(m.sb + pre, BUF - pre, g_root, m.rel)) return false;
    prepare();
    return true;
}

bool mapA(const char *name, Mapped &m) {
    if (!name || !isActive()) return false;
    wchar_t w[BUF];
    if (!MultiByteToWideChar(CP_ACP, 0, name, -1, w, BUF)) return false;
    return mapW(w, m);
}

// Names a file in ducielperf.log the first time it is redirected.
void note(const Mapped &m, const char *what) {
    uint32_t h = pathHash(m.rel);
    EnterCriticalSection(&g_cs);
    bool seen = false;
    for (int i = 0; i < g_seen_n && !seen; i++) seen = g_seen[i] == h;
    if (!seen) {
        g_files++;
        if (g_seen_n < SEEN) {
            g_seen[g_seen_n++] = h;
            char u[BUF * 3];
            toUtf8(m.rel, u, sizeof u);
            LOG("replay sandbox: %s %s -> Replays\\Sandbox\\%s", what, u, u);
        } else if (g_seen_n == SEEN) {
            g_seen_n++;
            LOG("replay sandbox: more files redirected (not listed)");
        }
    }
    LeaveCriticalSection(&g_cs);
}

HANDLE createMapped(Mapped &m, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl, HANDLE t) {
    bool in_sb = existsW(m.sb);
    if (!writeIntent(acc, disp)) return o_CreateFileW(in_sb ? m.sb : m.full, acc, share, sa, disp, fl, t);
    ensureParents(m.sb);
    switch (prepareWrite(disp, in_sb, !in_sb && existsW(m.full))) {
    case PREP_COPY: CopyFileW(m.full, m.sb, TRUE); break; // opened read-write: it reads the file back
    case PREP_CREATE: disp = CREATE_ALWAYS; break;
    case PREP_NONE: break;
    }
    note(m, "write");
    return o_CreateFileW(m.sb, acc, share, sa, disp, fl, t);
}

HANDLE WINAPI dCreateFileW(LPCWSTR name, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl,
                           HANDLE t) {
    Mapped m;
    if (!mapW(name, m)) return o_CreateFileW(name, acc, share, sa, disp, fl, t);
    return createMapped(m, acc, share, sa, disp, fl, t);
}

HANDLE WINAPI dCreateFileA(LPCSTR name, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl,
                           HANDLE t) {
    Mapped m;
    if (!mapA(name, m)) return o_CreateFileA(name, acc, share, sa, disp, fl, t);
    return createMapped(m, acc, share, sa, disp, fl, t);
}

DWORD attrMapped(const Mapped &m) {
    DWORD a = o_GetAttrW(m.sb);
    return a != INVALID_FILE_ATTRIBUTES ? a : o_GetAttrW(m.full);
}

DWORD WINAPI dGetAttrW(LPCWSTR name) {
    Mapped m;
    return mapW(name, m) ? attrMapped(m) : o_GetAttrW(name);
}

DWORD WINAPI dGetAttrA(LPCSTR name) {
    Mapped m;
    return mapA(name, m) ? attrMapped(m) : o_GetAttrA(name);
}

BOOL attrExMapped(const Mapped &m, GET_FILEEX_INFO_LEVELS lv, LPVOID out) {
    return o_GetAttrExW(m.sb, lv, out) || o_GetAttrExW(m.full, lv, out);
}

BOOL WINAPI dGetAttrExW(LPCWSTR name, GET_FILEEX_INFO_LEVELS lv, LPVOID out) {
    Mapped m;
    return mapW(name, m) ? attrExMapped(m, lv, out) : o_GetAttrExW(name, lv, out);
}

BOOL WINAPI dGetAttrExA(LPCSTR name, GET_FILEEX_INFO_LEVELS lv, LPVOID out) {
    Mapped m;
    return mapA(name, m) ? attrExMapped(m, lv, out) : o_GetAttrExA(name, lv, out);
}

// The sandbox's copy only. A file only the real folder has is reported deleted and kept.
BOOL deleteMapped(const Mapped &m) {
    if (o_DeleteW(m.sb)) return TRUE;
    DWORD err = GetLastError();
    if ((err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) && existsW(m.full)) {
        note(m, "delete (the real file is kept)");
        return TRUE;
    }
    SetLastError(err);
    return FALSE;
}

BOOL WINAPI dDeleteW(LPCWSTR name) {
    Mapped m;
    return mapW(name, m) ? deleteMapped(m) : o_DeleteW(name);
}

BOOL WINAPI dDeleteA(LPCSTR name) {
    Mapped m;
    return mapA(name, m) ? deleteMapped(m) : o_DeleteA(name);
}

// One or both ends mapped (ms / md null: not mapped; src and dst the caller's).
BOOL moveMapped(Mapped *ms, Mapped *md, LPCWSTR src, LPCWSTR dst, DWORD flags) {
    LPCWSTR s = src, d = dst;
    if (md) {
        ensureParents(md->sb);
        note(*md, "write");
        d = md->sb;
        flags |= MOVEFILE_COPY_ALLOWED;
    }
    if (ms) {
        if (existsW(ms->sb)) s = ms->sb;
        else if (existsW(ms->full)) // a real file moved: copied, the real one stays
            return d ? CopyFileW(ms->full, d, !(flags & MOVEFILE_REPLACE_EXISTING)) : TRUE;
        else s = ms->sb; // not found, as it would be
    }
    return o_MoveExW(s, d, flags);
}

BOOL moveW(LPCWSTR src, LPCWSTR dst, DWORD flags, bool *handled) {
    Mapped ms, md;
    bool a = mapW(src, ms), b = dst && mapW(dst, md);
    *handled = a || b;
    return *handled ? moveMapped(a ? &ms : nullptr, b ? &md : nullptr, src, dst, flags) : FALSE;
}

BOOL moveA(LPCSTR src, LPCSTR dst, DWORD flags, bool *handled) {
    *handled = false;
    if (!isActive() || !src) return FALSE;
    wchar_t ws[BUF], wd[BUF];
    if (!MultiByteToWideChar(CP_ACP, 0, src, -1, ws, BUF)) return FALSE;
    if (dst && !MultiByteToWideChar(CP_ACP, 0, dst, -1, wd, BUF)) return FALSE;
    return moveW(ws, dst ? wd : nullptr, flags, handled);
}

BOOL WINAPI dMoveExW(LPCWSTR src, LPCWSTR dst, DWORD flags) {
    bool h;
    BOOL r = moveW(src, dst, flags, &h);
    return h ? r : o_MoveExW(src, dst, flags);
}

BOOL WINAPI dMoveExA(LPCSTR src, LPCSTR dst, DWORD flags) {
    bool h;
    BOOL r = moveA(src, dst, flags, &h);
    return h ? r : o_MoveExA(src, dst, flags);
}

BOOL WINAPI dMoveW(LPCWSTR src, LPCWSTR dst) {
    bool h;
    BOOL r = moveW(src, dst, MOVEFILE_COPY_ALLOWED, &h);
    return h ? r : o_MoveW(src, dst);
}

BOOL WINAPI dMoveA(LPCSTR src, LPCSTR dst) {
    bool h;
    BOOL r = moveA(src, dst, MOVEFILE_COPY_ALLOWED, &h);
    return h ? r : o_MoveA(src, dst);
}

BOOL createDirMapped(Mapped &m, LPSECURITY_ATTRIBUTES sa) {
    ensureParents(m.sb);
    return o_CreateDirW(m.sb, sa);
}

BOOL WINAPI dCreateDirW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa) {
    Mapped m;
    return mapW(name, m) ? createDirMapped(m, sa) : o_CreateDirW(name, sa);
}

BOOL WINAPI dCreateDirA(LPCSTR name, LPSECURITY_ATTRIBUTES sa) {
    Mapped m;
    return mapA(name, m) ? createDirMapped(m, sa) : o_CreateDirA(name, sa);
}

// KernelBase's export (kernel32's file functions and the CRT's both end there), else kernel32's.
void *resolve(const char *name) {
    void *p = nullptr;
    if (HMODULE kb = GetModuleHandleA("kernelbase.dll")) p = (void *)GetProcAddress(kb, name);
    if (!p) p = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), name);
    return p;
}

template <typename F>
bool hookApi(const char *name, F detour, F *original) {
    void *p = resolve(name);
    if (!p) {
        LOG("replay sandbox: %s not found", name);
        return false;
    }
    char label[64];
    snprintf(label, sizeof label, "%s (replay sandbox)", name);
    bool ok = hook((uintptr_t)p, detour, original, label);
    if (!*original) *original = (F)p; // not hooked: the detours still call it
    return ok;
}

} // namespace

bool install(const wchar_t *game_dir, bool bench_session) {
    if (!config_int("replay_sandbox", 1)) {
        LOG("replay sandbox: off (replay_sandbox=0): replays write into CustomData, Imports and the combat log");
        return false;
    }
    if (game_dir) {
        if (wcslen(game_dir) + 20 >= MAX_PATH) return false;
        wcscpy(g_game, game_dir);
    } else {
        DWORD n = GetModuleFileNameW(nullptr, g_game, MAX_PATH);
        wchar_t *slash = n && n < MAX_PATH ? wcsrchr(g_game, L'\\') : nullptr;
        if (!slash || (size_t)(slash - g_game) + 20 >= MAX_PATH) return false;
        slash[1] = 0;
    }
    size_t gl = wcslen(g_game);
    if (gl == 0 || g_game[gl - 1] != L'\\') return false;
    _snwprintf(g_root, MAX_PATH, L"%lsReplays\\Sandbox\\", g_game);
    g_root[MAX_PATH - 1] = 0;
    InitializeCriticalSection(&g_cs);
    // Every original is set (trampoline or the function) before any detour can run.
    bool ok = hookApi("GetFileAttributesW", &dGetAttrW, &o_GetAttrW);
    ok &= hookApi("CreateDirectoryW", &dCreateDirW, &o_CreateDirW);
    ok &= hookApi("DeleteFileW", &dDeleteW, &o_DeleteW);
    ok &= hookApi("MoveFileExW", &dMoveExW, &o_MoveExW);
    ok &= hookApi("CreateFileW", &dCreateFileW, &o_CreateFileW);
    ok &= hookApi("CreateFileA", &dCreateFileA, &o_CreateFileA);
    ok &= hookApi("GetFileAttributesA", &dGetAttrA, &o_GetAttrA);
    ok &= hookApi("GetFileAttributesExW", &dGetAttrExW, &o_GetAttrExW);
    ok &= hookApi("GetFileAttributesExA", &dGetAttrExA, &o_GetAttrExA);
    ok &= hookApi("DeleteFileA", &dDeleteA, &o_DeleteA);
    ok &= hookApi("MoveFileExA", &dMoveExA, &o_MoveExA);
    ok &= hookApi("MoveFileW", &dMoveW, &o_MoveW);
    ok &= hookApi("MoveFileA", &dMoveA, &o_MoveA);
    ok &= hookApi("CreateDirectoryA", &dCreateDirA, &o_CreateDirA);
    if (!o_CreateFileW || !o_GetAttrW || !o_GetAttrExW || !o_DeleteW || !o_MoveExW || !o_CreateDirW) {
        LOG("replay sandbox: file functions not found, off");
        return false;
    }
    g_installed = true;
    if (bench_session) {
        g_bench = 1;
        g_clear_pending = 1;
    }
    char u[MAX_PATH * 3];
    toUtf8(g_root, u, sizeof u);
    LOG("replay sandbox: %s; during replays%s, CustomData, Imports and the combat / chat logs are written to %s",
        ok ? "installed" : "installed, some hooks failed", bench_session ? " (all of this benchmark game)" : "", u);
    return true;
}

void setReplaying(bool on) {
    if (!g_installed) return;
    bool was = isActive();
    g_replaying = on ? 1 : 0;
    if (on && !was) {
        g_clear_pending = 1;
        LOG("replay sandbox: on (replay started)");
    } else if (!on && was && !isActive()) {
        LOG("replay sandbox: off (live play again); %ld file(s) of the replay in Replays\\Sandbox\\", (long)g_files);
    }
}

bool active() { return g_installed && isActive(); }
bool installed() { return g_installed; }
unsigned redirectedFiles() { return (unsigned)g_files; }

} // namespace replaysandbox
