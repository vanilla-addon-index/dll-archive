// Frame method lookup cache: the memo (pure logic, no game access; tested by
// tests/test_methodcache.cpp). The hooks are in perf_methodcache.cpp.
//
// Every frame:Method() call goes through the frame metatable's __index
// (0x7020B0). The client never stores the method in the frame's table, so
// each call: fetches the C++ object from t[0], then calls its class resolver
// (vtable slot 2), which looks the name up in the class's method table
// (0x702000: name hash, bucket walk, string compare) and, on a miss, calls
// its parent class's resolver directly, and so on up to a root class. All 23
// resolvers in the 1.12.1 client have that shape (checked): the instance is
// only passed along, so the answer depends on the class (its vtable) and the
// name alone, and the method tables do not change once built. Idea from
// wow_turbo (github.com/athei/wow-mods, MIT).
//
// The memo maps (vtable, interned name pointer) -> the registry ref of the
// method (0 = no such method). A hit then pushes registry[ref] with the
// client's own lua_rawgeti, exactly as the resolver ends, or nil with
// lua_pushnil. The name's bytes are kept too and compared on a hit: an
// interned string can be collected and its address reused by another name.
#pragma once

#include <stdint.h>
#include <string.h>

namespace methodcache {

constexpr int SETS = 2048; // power of two (8192 entries, 512 KB: a session stores a few thousand keys)
constexpr int WAYS = 4;
constexpr int MAX_NAME = 47; // longer names are not cached

struct Entry {
    uint32_t vtbl;  // 0 = empty
    uint32_t name;  // interned string bytes (TString + 0x10)
    uint32_t ref;   // registry ref of the method, 0 = no method
    uint32_t len;
    char bytes[MAX_NAME + 1];
};

// Why a finished lookup was not stored (see storable()).
enum Reason {
    STORE,
    R_NOT_WALKED,  // 0x702000 never ran: another DLL answered by itself
    R_UNBUILT,     // a method table on the way was not built yet
    R_UNKNOWN,     // 0x702000 answered but its ref was not found again, or a lookup ran inside a lookup
    R_FOUND_NIL,   // 0x702000 found a method but __index returned nil
    R_OTHER_VALUE, // no method in the class tables, yet a value was returned (another DLL)
    R_TOO_LONG,    // name longer than MAX_NAME
    R_RESULTS,     // __index did not return exactly one value
    N_REASONS
};
inline const char *reasonName(int r) {
    static const char *const k[N_REASONS] = {"stored",    "no 0x702000 call", "table not built",
                                             "ref unknown", "method but nil",  "value from elsewhere",
                                             "name too long", "result count"};
    return r >= 0 && r < N_REASONS ? k[r] : "?";
}

struct Stats {
    uint32_t hits, nil_hits, misses, stored, not_stored, delegated, evictions, clears, checked, mismatches;
    uint32_t not_stored_by[N_REASONS];
};

struct Memo {
    Entry e[SETS][WAYS];
    uint32_t cursor;

    // Mixed from both halves: names are heap addresses a few bytes apart and
    // vtables sit close together in .rdata, so neither alone spreads well.
    static uint32_t setOf(uint32_t vtbl, uint32_t name) {
        uint64_t k = (uint64_t)vtbl | (uint64_t)name << 32;
        k = (k ^ (k >> 29)) * 0x9E3779B97F4A7C15ull;
        return (uint32_t)(k >> 40) & (SETS - 1);
    }

    void clear() { memset(e, 0, sizeof e); }

    // The entry for (vtbl, name) whose bytes match, or nullptr.
    const Entry *find(uint32_t vtbl, uint32_t name, uint32_t len) const {
        if (len > MAX_NAME) return nullptr;
        const Entry *set = e[setOf(vtbl, name)];
        for (int w = 0; w < WAYS; w++) {
            const Entry &x = set[w];
            if (x.vtbl == vtbl && x.name == name && x.len == len &&
                memcmp(x.bytes, (const void *)(uintptr_t)name, len) == 0)
                return &x;
        }
        return nullptr;
    }

    // Stores (vtbl, name) -> ref; returns false when the name is too long.
    bool put(uint32_t vtbl, uint32_t name, uint32_t len, uint32_t ref, Stats &st) {
        if (len > MAX_NAME || !vtbl) return false;
        Entry *set = e[setOf(vtbl, name)];
        Entry *slot = nullptr;
        for (int w = 0; w < WAYS && !slot; w++)
            if (set[w].vtbl == 0 || (set[w].vtbl == vtbl && set[w].name == name)) slot = &set[w];
        if (!slot) {
            slot = &set[cursor++ % WAYS];
            st.evictions++;
        }
        slot->vtbl = vtbl;
        slot->name = name;
        slot->ref = ref;
        slot->len = len;
        memcpy(slot->bytes, (const void *)(uintptr_t)name, len);
        slot->bytes[len] = 0;
        return true;
    }

    void remove(const Entry *x) {
        if (x) const_cast<Entry *>(x)->vtbl = 0;
    }
};

// What the resolvers (0x702000) saw during one uncached lookup.
struct Walk {
    bool walked;  // at least one 0x702000 call (else another DLL answered alone)
    bool unbuilt; // a method table not built yet (mask -1): its answer may change
    bool unknown; // 0x702000 answered but its ref could not be found again
    uint32_t ref; // ref of the method 0x702000 found (0 = none)
    uint32_t unbuilt_table; // the first unbuilt table seen (for the log)
};

// Whether a finished lookup may be stored, and as which ref.
//   pushed_nil: the value __index returned is nil.
// Stored only when the resolver chain ran through 0x702000 with every table
// built, and the result is either the method 0x702000 found or a nil that
// no other code could have produced (no ref found and nil returned).
inline Reason storable(const Walk &w, bool pushed_nil, uint32_t *ref) {
    if (w.unknown) return R_UNKNOWN;
    if (!w.walked) return R_NOT_WALKED;
    if (w.unbuilt) return R_UNBUILT;
    if (w.ref) {
        if (pushed_nil) return R_FOUND_NIL;
        *ref = w.ref;
        return STORE;
    }
    if (!pushed_nil) return R_OTHER_VALUE; // another DLL's resolver answered
    *ref = 0;
    return STORE;
}

// --- Stack pushes as the client does them (0.9.37: the hit path without API calls) ------
// WoW's TObject (16 bytes): +0 tag, +4 taint word, +8 value (+0xC rest of a number).
// Taint globals: the current owner (0xCEEAC0) and "tainting on" (0xCEEAC4).
struct Taint {
    uint32_t *cur;
    const uint32_t *on;
};

// lua_rawgeti's copy (0x6F3C35..0x6F3C7B): src's 16 bytes onto dst; a set taint
// word travels with the copy and becomes the current owner while tainting is on;
// an unset one takes the current owner.
inline void pushCopy(uint32_t *dst, const uint32_t *src, Taint t) {
    dst[0] = src[0], dst[1] = src[1], dst[2] = src[2], dst[3] = src[3];
    if (src[1]) {
        if (*t.on) *t.cur = src[1];
    } else {
        dst[1] = *t.cur;
    }
}

// lua_pushnil (0x6F37F0): tag 0, taint = the current owner (the value words are left as they are).
inline void pushNil(uint32_t *dst, Taint t) {
    dst[0] = 0;
    dst[1] = *t.cur;
}

// What lua_rawgeti(L, 1, 0) + lua_settop(L, -2) leave behind (the hit path skips
// them): only the current owner, from a set taint word while tainting is on.
inline void readTaint(const uint32_t *slot, Taint t) {
    if (slot[1] && *t.on) *t.cur = slot[1];
}

} // namespace methodcache
