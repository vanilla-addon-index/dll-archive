#include "core.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "MinHook.h"
#include "timing.h"

// =============================================================================
// Logging
// =============================================================================

static HANDLE g_log = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_log_cs;
static bool g_log_cs_init = false;

void log_open() {
    if (!g_log_cs_init) {
        InitializeCriticalSection(&g_log_cs);
        g_log_cs_init = true;
    }
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    char *slash = strrchr(path, '\\');
    if (!slash) return;
    slash[1] = 0;
    if (strlen(path) + 32 >= MAX_PATH) return;
    strcat(path, "Logs");
    CreateDirectoryA(path, NULL);
    strcat(path, "\\ducielperf.log");
    g_log = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

void log_close() {
    if (g_log != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log);
        g_log = INVALID_HANDLE_VALUE;
    }
}

void log_write(const char *fmt, ...) {
    if (g_log == INVALID_HANDLE_VALUE) return;
    char buf[1024];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = snprintf(buf, sizeof buf, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(buf + n, sizeof buf - n - 2, fmt, ap);
    va_end(ap);
    if (m < 0) m = 0;
    n += m;
    if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
    if (n > 0 && buf[n - 1] != '\n') buf[n++] = '\n';
    EnterCriticalSection(&g_log_cs);
    DWORD w;
    WriteFile(g_log, buf, (DWORD)n, &w, NULL);
    LeaveCriticalSection(&g_log_cs);
}

// =============================================================================
// Config: <WoW>\ducielperf.cfg, one key=value per line (# or ; comments)
// =============================================================================

// Startup reads ducielperf.cfg once (config_cache_begin/end around the module
// installs): config_int was opening and parsing the file for each of ~90 keys
// inside DllMain. Outside a cache the file is read on every call, as before.
constexpr size_t CFG_MAX = 16384; // as config_set_int's buffer
static char g_cfg_text[CFG_MAX];
static size_t g_cfg_len;
static int g_cfg_depth;

static void cacheStore(const char *text, size_t len) {
    if (g_cfg_depth <= 0) return;
    if (len > CFG_MAX - 1) len = CFG_MAX - 1;
    memcpy(g_cfg_text, text, len);
    g_cfg_text[len] = 0;
    g_cfg_len = len;
}

// Whole file (up to CFG_MAX - 1 bytes, zero-terminated for atoi); false when it cannot be opened.
static bool readConfig(const char *path, char *text, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    *len = fread(text, 1, CFG_MAX - 1, f);
    text[*len] = 0;
    fclose(f);
    return true;
}

static bool configPath(char *path, const char *name) {
    DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);
    char *slash = n && n < MAX_PATH ? strrchr(path, '\\') : nullptr;
    if (!slash || (size_t)(slash - path) + 24 >= MAX_PATH) return false;
    strcpy(slash + 1, name);
    return true;
}

// Is `line` a "key = value" line for `key`?
static bool isKeyLine(const char *line, const char *key) {
    while (*line == ' ' || *line == '\t') line++;
    size_t klen = strlen(key);
    if (strncmp(line, key, klen) != 0) return false;
    line += klen;
    while (*line == ' ' || *line == '\t') line++;
    return *line == '=';
}

bool config_set_int(const char *key, int value) {
    char path[MAX_PATH], tmp[MAX_PATH];
    if (!configPath(path, "ducielperf.cfg") || !configPath(tmp, "ducielperf.cfg.tmp")) return false;
    // Keep every other line (comments, unknown keys); replace the first line
    // for `key`, drop later duplicates, append when missing.
    static char out[16384];
    size_t len = 0;
    bool written = false;
    FILE *f = fopen(path, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            size_t n = strlen(line);
            if (isKeyLine(line, key)) {
                if (written) continue;
                written = true;
                n = (size_t)snprintf(line, sizeof line, "%s=%d\n", key, value);
            } else if (n && line[n - 1] != '\n' && n + 1 < sizeof line) {
                line[n++] = '\n';
                line[n] = 0;
            }
            if (len + n >= sizeof out) break;
            memcpy(out + len, line, n);
            len += n;
        }
        fclose(f);
    }
    if (!written) len += (size_t)snprintf(out + len, sizeof out - len, "%s=%d\n", key, value);
    FILE *w = fopen(tmp, "wb");
    if (!w) return false;
    bool ok = fwrite(out, 1, len, w) == len;
    ok &= fclose(w) == 0;
    if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileA(tmp);
        LOG("config: could not write %s", path);
        return false;
    }
    cacheStore(out, len);
    return true;
}

// Value of the last "key = value" line in text, or def.
static int parseInt(const char *text, size_t len, const char *key, int def) {
    int value = def;
    size_t klen = strlen(key);
    const char *p = text, *end = text + len;
    while (p < end) {
        const char *eol = (const char *)memchr(p, '\n', (size_t)(end - p));
        const char *next = eol ? eol + 1 : end;
        while (p < next && (*p == ' ' || *p == '\t')) p++;
        if ((size_t)(next - p) > klen && strncmp(p, key, klen) == 0) {
            p += klen;
            while (p < next && (*p == ' ' || *p == '\t')) p++;
            if (p < next && *p == '=') value = atoi(p + 1); // atoi stops at the line end
        }
        p = next;
    }
    return value;
}

int config_int(const char *key, int def) {
    if (g_cfg_depth > 0) return parseInt(g_cfg_text, g_cfg_len, key, def);
    char path[MAX_PATH];
    if (!configPath(path, "ducielperf.cfg")) return def;
    char text[CFG_MAX];
    size_t len;
    if (!readConfig(path, text, &len)) return def;
    return parseInt(text, len, key, def);
}

void config_cache_begin() {
    if (g_cfg_depth++ > 0) return;
    char path[MAX_PATH];
    if (!configPath(path, "ducielperf.cfg") || !readConfig(path, g_cfg_text, &g_cfg_len)) g_cfg_len = 0;
    g_cfg_text[g_cfg_len] = 0;
}

void config_cache_end() {
    if (g_cfg_depth > 0) g_cfg_depth--;
}

// =============================================================================
// Hooks
// =============================================================================

bool hooks_init() {
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) {
        LOG("MinHook init failed: %s", MH_StatusToString(s));
        return false;
    }
    return true;
}

bool hook_create(uintptr_t target, void *detour, void **original, const char *name) {
    MH_STATUS s = MH_CreateHook((LPVOID)target, detour, original);
    if (s != MH_OK) {
        LOG("hook %s @0x%08X FAILED: %s", name, (unsigned)target, MH_StatusToString(s));
        return false;
    }
    DLOG("hook %s @0x%08X queued", name, (unsigned)target);
    return true;
}

bool hooks_enable_all() {
    MH_STATUS s = MH_EnableHook(MH_ALL_HOOKS);
    if (s != MH_OK) {
        LOG("enabling hooks failed: %s", MH_StatusToString(s));
        return false;
    }
    return true;
}

// Hook batches (0.9.46). Every MH_EnableHook / MH_DisableHook suspends every
// other thread of the game (a Toolhelp snapshot of all threads, then one
// SuspendThread each), and framestats switched on dozens of hooks in one
// frame: a 249 ms login-screen freeze in MinHook's freeze code (23 Nov).
// Inside a batch they are queued and applied with a single freeze.
// Main thread only (MinHook's own lock covers the rest).
static int g_batch;
static int g_batch_queued;

void hooks_batch_begin() { g_batch++; }

bool hooks_batch_end() {
    if (g_batch <= 0 || --g_batch > 0) return true;
    if (!g_batch_queued) return true;
    int n = g_batch_queued;
    g_batch_queued = 0;
    const int64_t t0 = timing::now();
    MH_STATUS s = MH_ApplyQueued();
    const double apply_ms = timing::msSince(t0);
    if (s != MH_OK) {
        LOG("applying %d queued hooks failed: %s", n, MH_StatusToString(s));
        return false;
    }
    LOG("hooks: %d changes applied at once in %.1f ms", n, apply_ms);
    return true;
}

bool hook_set_enabled(uintptr_t target, void *detour, void **original, bool enabled, const char *name) {
    if (enabled && *original == nullptr) {
        MH_STATUS c = MH_CreateHook((LPVOID)target, detour, original);
        if (c != MH_OK && c != MH_ERROR_ALREADY_CREATED) {
            LOG("hook %s @0x%08X FAILED: %s", name, (unsigned)target, MH_StatusToString(c));
            return false;
        }
    }
    if (*original == nullptr) {
        // MH_ERROR_ALREADY_CREATED: another module of this DLL hooks the same
        // address (MinHook: one hook per address) and our detour is not in it.
        if (enabled)
            LOG("hook %s @0x%08X FAILED: address already hooked by another ducielperf module", name,
                (unsigned)target);
        return !enabled; // never created: already off
    }
    // In a batch (0.9.46): queued, applied by hooks_batch_end with one thread freeze.
    MH_STATUS s = g_batch ? (enabled ? MH_QueueEnableHook((LPVOID)target) : MH_QueueDisableHook((LPVOID)target))
                          : (enabled ? MH_EnableHook((LPVOID)target) : MH_DisableHook((LPVOID)target));
    if (g_batch && s == MH_OK) g_batch_queued++;
    if (s != MH_OK && s != MH_ERROR_ENABLED && s != MH_ERROR_DISABLED) {
        LOG("hook %s @0x%08X %s FAILED: %s", name, (unsigned)target, enabled ? "enable" : "disable",
            MH_StatusToString(s));
        return false;
    }
    return true;
}

void hook_remove(uintptr_t target) { MH_RemoveHook((LPVOID)target); }

void hooks_disable_all() { MH_DisableHook(MH_ALL_HOOKS); }

void hooks_uninit() { MH_Uninitialize(); }

void patch_bytes(uintptr_t target, const void *bytes, size_t len) {
    DWORD old;
    if (!VirtualProtect((LPVOID)target, len, PAGE_EXECUTE_READWRITE, &old)) return;
    memcpy((void *)target, bytes, len);
    VirtualProtect((LPVOID)target, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (LPCVOID)target, len);
}

// =============================================================================
// Module mutexes
// =============================================================================

static HANDLE g_mutexes[16];
static int g_mutex_count = 0;

bool module_mutex_acquire(const char *module_name, const char *legacy_prefix) {
    char name[96];
    if (legacy_prefix)
        snprintf(name, sizeof name, "Local\\%s_%lu", legacy_prefix, GetCurrentProcessId());
    else
        snprintf(name, sizeof name, "Local\\WeirdUtils_%s_%lu", module_name, GetCurrentProcessId());
    HANDLE m = CreateMutexA(NULL, TRUE, name);
    if (m == NULL) return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(m);
        LOG("[%s] another DLL already owns this module, skipping", module_name);
        return false;
    }
    if (g_mutex_count < 16) g_mutexes[g_mutex_count++] = m;
    return true;
}

void module_mutexes_release() {
    for (int i = 0; i < g_mutex_count; i++) {
        ReleaseMutex(g_mutexes[i]);
        CloseHandle(g_mutexes[i]);
    }
    g_mutex_count = 0;
}
