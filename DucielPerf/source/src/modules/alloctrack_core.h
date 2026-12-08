// Per-addon Lua allocation accounting: attribution logic.
// Shared by alloctrack.cpp (in game) and tests/bench_alloctrack.cpp.
//
// Attribution: the Lua function currently running on the allocating
// lua_State, found by walking its call records (CallInfo) from the newest.
// C functions (game API) are skipped, so their allocations are charged to
// the Lua code that called them. A vararg function's `arg` table is
// charged to that function (varargBegin/varargEnd around adjust_varargs
// 0x6F6200). The function's source file name
// ("Interface\AddOns\<Folder>\...") names the bucket.
//
// WoW 1.12.1 (build 5875) Lua 5.0 layout, verified against the client:
//   lua_State: +0x08 top, +0x0C base, +0x14 ci, +0x18 stack_last, +0x1C stack,
//              +0x24 end_ci, +0x28 base_ci          (lua_gettop 0x6F3070,
//              luaD_precall 0x6F6050)
//   CallInfo (0x18 bytes): +0x00 base, +0x04 top, +0x08 state
//   TObject (16 bytes): +0x00 tt (6 = function), +0x08 value
//   Closure: +0x06 isC, +0x0C Proto* (Lua) / lua_CFunction (C)
//   Proto: +0x20 source (TString*)   (numparams +0x45 / is_vararg +0x46 match)
//   TString: +0x08 hash, +0x0C len, +0x10 bytes
// The function of a call record is the stack slot just below its base.
#pragma once

#include <stdint.h>
#include <string.h>

namespace alloctrack {

constexpr int MAX_BUCKETS = 512;
constexpr int NAME_LEN = 48;
constexpr int B_ENGINE = 0;  // no Lua function running (engine, event setup)
constexpr int B_UNKNOWN = 1; // Lua code whose source isn't an addon file
constexpr int CACHE_SIZE = 2048; // power of two
constexpr int MAX_WALK = 8;      // call records inspected per allocation

struct Bucket {
    char name[NAME_LEN];
    uint64_t bytes;
    uint32_t count;
};

struct CacheEntry {
    uint32_t ts, hash, len;
    int32_t bucket;
};

struct State {
    Bucket buckets[MAX_BUCKETS];
    int count;
    CacheEntry cache[CACHE_SIZE];
    // While the client builds a vararg function's `arg` table (adjust_varargs,
    // called by luaD_precall before the callee's call record exists), its
    // allocations are charged to the callee, not to the caller.
    uint32_t vararg_L, vararg_src;
    // Unresolved source names seen (for diagnostics), first few only.
    void (*on_unknown)(const char *src, uint32_t len);
};

inline uint32_t rd32(uint32_t a) { return *(const volatile uint32_t *)(uintptr_t)a; }
inline uint8_t rd8(uint32_t a) { return *(const volatile uint8_t *)(uintptr_t)a; }

inline void reset(State &s) {
    for (int i = 0; i < s.count; i++) {
        s.buckets[i].bytes = 0;
        s.buckets[i].count = 0;
    }
}

inline void init(State &s) {
    memset(&s, 0, sizeof s);
    strcpy(s.buckets[B_ENGINE].name, "(engine)");
    strcpy(s.buckets[B_UNKNOWN].name, "(unknown)");
    s.count = 2;
}

inline int findOrAddBucket(State &s, const char *name, size_t n) {
    if (n == 0 || n >= NAME_LEN) return B_UNKNOWN;
    for (int i = 0; i < s.count; i++)
        if (strlen(s.buckets[i].name) == n && memcmp(s.buckets[i].name, name, n) == 0) return i;
    if (s.count >= MAX_BUCKETS) return B_UNKNOWN;
    Bucket &b = s.buckets[s.count];
    memcpy(b.name, name, n);
    b.name[n] = 0;
    return s.count++;
}

inline bool prefixFold(const char *s, size_t n, const char *prefix) {
    size_t i = 0;
    for (; prefix[i]; i++) {
        if (i >= n) return false;
        char a = s[i], b = prefix[i];
        if (a >= 'A' && a <= 'Z') a += 32;
        if (a == '/') a = '\\';
        if (a != b) return false;
    }
    return true;
}

// Source chunk name -> bucket. Slow path, runs once per distinct source.
inline int resolveSource(State &s, const char *src, uint32_t len) {
    const char *p = src;
    size_t n = len;
    if (n && (*p == '@' || *p == '=')) {
        p++;
        n--;
    }
    static const char addons[] = "interface\\addons\\"; // lower case for prefixFold
    if (prefixFold(p, n, addons)) {
        const char *f = p + sizeof addons - 1;
        size_t fn = 0, rest = n - (sizeof addons - 1);
        while (fn < rest && f[fn] != '\\' && f[fn] != '/') fn++;
        return findOrAddBucket(s, f, fn);
    }
    if (prefixFold(p, n, "interface\\framexml\\")) return findOrAddBucket(s, "FrameXML", 8);
    if (prefixFold(p, n, "interface\\gluexml\\")) return findOrAddBucket(s, "GlueXML", 7);
    // SavedVariables being loaded: WTF\Account\...\SavedVariables\<Addon>.lua
    // (account and character files) -> "SV:<Addon>"
    if (prefixFold(p, n, "wtf\\") || prefixFold(p, n, "wtf/")) {
        size_t start = n;
        while (start > 0 && p[start - 1] != '\\' && p[start - 1] != '/') start--;
        size_t end = n;
        if (end - start > 4 && prefixFold(p + end - 4, 4, ".lua")) end -= 4;
        char name[NAME_LEN];
        if (end > start && end - start + 3 < NAME_LEN) {
            memcpy(name, "SV:", 3);
            memcpy(name + 3, p + start, end - start);
            return findOrAddBucket(s, name, end - start + 3);
        }
    }
    if (s.on_unknown) s.on_unknown(src, len);
    return B_UNKNOWN;
}

inline int bucketForSource(State &s, uint32_t ts) {
    uint32_t hash = rd32(ts + 0x08), len = rd32(ts + 0x0C);
    uint32_t idx = ((ts >> 4) ^ hash) & (CACHE_SIZE - 1);
    for (int probe = 0; probe < 8; probe++) {
        CacheEntry &e = s.cache[(idx + probe) & (CACHE_SIZE - 1)];
        if (e.ts == ts && e.hash == hash && e.len == len) return e.bucket;
        if (e.ts == 0) break;
    }
    int b = len < 4096 ? resolveSource(s, (const char *)(uintptr_t)(ts + 0x10), len) : B_UNKNOWN;
    CacheEntry &slot = s.cache[idx]; // replace the home slot (TStrings can be freed and reused)
    slot.ts = ts;
    slot.hash = hash;
    slot.len = len;
    slot.bucket = b;
    return b;
}

// Bucket for an allocation made on lua_State L (0 = no state).
inline int currentBucket(State &s, uint32_t L) {
    if (L < 0x10000) return B_ENGINE;
    if (s.vararg_src && L == s.vararg_L) return bucketForSource(s, s.vararg_src);
    uint32_t ci = rd32(L + 0x14), base_ci = rd32(L + 0x28), end_ci = rd32(L + 0x24);
    uint32_t stack = rd32(L + 0x1C), stack_last = rd32(L + 0x18);
    if (ci < base_ci || ci > end_ci || ((ci - base_ci) % 0x18) != 0) return B_ENGINE; // inconsistent: be safe
    for (int i = 0; i < MAX_WALK && ci > base_ci; i++, ci -= 0x18) {
        uint32_t base = rd32(ci);
        if (base < stack + 16 || base > stack_last) return B_ENGINE;
        uint32_t func = base - 16;
        if (rd32(func) != 6) continue; // not a function slot
        uint32_t cl = rd32(func + 8);
        if (cl < 0x10000) continue;
        if (rd8(cl + 6)) continue; // C function: charge the Lua code that called it
        uint32_t proto = rd32(cl + 0x0C);
        if (proto < 0x10000) return B_UNKNOWN;
        uint32_t src = rd32(proto + 0x20);
        if (src < 0x10000) return B_UNKNOWN;
        return bucketForSource(s, src);
    }
    return B_ENGINE;
}

// adjust_varargs(L, nfixargs, base) is about to run: the called function is
// the stack slot just below base. Returns the previous state for varargEnd.
struct VarargSaved {
    uint32_t L, src;
};
inline VarargSaved varargBegin(State &s, uint32_t L, uint32_t base) {
    VarargSaved prev{s.vararg_L, s.vararg_src};
    uint32_t src = 0;
    if (L >= 0x10000 && base >= 0x10010) {
        uint32_t func = base - 16;
        if (rd32(func) == 6) {
            uint32_t cl = rd32(func + 8);
            if (cl >= 0x10000 && !rd8(cl + 6)) {
                uint32_t proto = rd32(cl + 0x0C);
                if (proto >= 0x10000) src = rd32(proto + 0x20);
                if (src < 0x10000) src = 0;
            }
        }
    }
    s.vararg_L = L;
    s.vararg_src = src; // 0: charge as usual (the caller)
    return prev;
}
inline void varargEnd(State &s, VarargSaved prev) {
    s.vararg_L = prev.L;
    s.vararg_src = prev.src;
}

inline void account(State &s, uint32_t L, uint32_t oldsize, uint32_t newsize) {
    if (newsize <= oldsize) return; // frees and shrinks are not allocations
    Bucket &b = s.buckets[currentBucket(s, L)];
    b.bytes += newsize - oldsize;
    b.count++;
}

} // namespace alloctrack
