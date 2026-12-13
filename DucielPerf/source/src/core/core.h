// Core services shared by all modules: logging, hooking, module mutexes.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DP_VERSION "1.0.1"

// --- Logging -----------------------------------------------------------------
// Writes to <WoW>\Logs\ducielperf.log. LOG is for rare events (startup,
// errors); DLOG is compiled out unless DP_DEBUG is defined.
void log_open();
void log_close();
void log_write(const char *fmt, ...);
#define LOG(...) log_write(__VA_ARGS__)
#ifdef DP_DEBUG
#define DLOG(...) log_write(__VA_ARGS__)
#else
#define DLOG(...) ((void)0)
#endif

// --- Hooks (MinHook) -----------------------------------------------------------
// hook_create queues a detour; hooks_enable_all activates every queued hook
// at once. `original` receives a pointer that calls the original function.
bool hooks_init();
bool hook_create(uintptr_t target, void *detour, void **original, const char *name);
bool hooks_enable_all();
void hooks_disable_all();
void hooks_uninit();
// Turn one hook on or off at runtime (creates it on first use). For hooks
// that should cost nothing while a feature is disabled.
bool hook_set_enabled(uintptr_t target, void *detour, void **original, bool enabled, const char *name);
// Between these, hook_set_enabled only queues: the changes take effect at the
// outermost hooks_batch_end, with one thread freeze instead of one per hook.
// Main thread only. Code bytes of a queued hook are unchanged until then.
void hooks_batch_begin();
bool hooks_batch_end();
// Remove a queued (or created) hook.
void hook_remove(uintptr_t target);
// Overwrite code bytes (handles page protection and instruction cache).
void patch_bytes(uintptr_t target, const void *bytes, size_t len);
// Reader and writer for the byte-patch helpers of the *_core.h headers, which take
// any callable (the host tests pass fakes): read_code(at, buf, n), write_code(at, bytes, n),
// with `at` an address or a pointer.
struct CodeReader {
    void operator()(uintptr_t at, void *buf, size_t n) const { memcpy(buf, (const void *)at, n); }
};
struct CodeWriter {
    void operator()(uintptr_t at, const void *bytes, size_t n) const { patch_bytes(at, bytes, n); }
    void operator()(const void *at, const void *bytes, size_t n) const { patch_bytes((uintptr_t)at, bytes, n); }
};
constexpr CodeReader read_code{};
constexpr CodeWriter write_code{};

template <typename F>
inline bool hook(uintptr_t target, F detour, F *original, const char *name) {
    return hook_create(target, (void *)detour, (void **)original, name);
}

// --- Config ---------------------------------------------------------------------
// Integer from <WoW>\ducielperf.cfg ("key=value" lines), or def.
int config_int(const char *key, int def);
// Write key=value into ducielperf.cfg (other lines kept). Main thread only.
bool config_set_int(const char *key, int value);
// Between these, config_int reads a copy of the file taken at the outermost begin
// (kept up to date by config_set_int) instead of opening it on every call. Startup only.
void config_cache_begin();
void config_cache_end();

// --- Module ownership mutexes ---------------------------------------------------
// WeirdUtils DLLs avoid installing a module twice per process with a named
// mutex. Claiming the same names makes leftover worldmarkers.dll /
// transmogfix.dll / weirdutils.dll copies skip these modules.
//   Local\WeirdUtils_<module>_<PID>   (legacy: Local\<prefix>_<PID>)
bool module_mutex_acquire(const char *module_name, const char *legacy_prefix = nullptr);
void module_mutexes_release();
