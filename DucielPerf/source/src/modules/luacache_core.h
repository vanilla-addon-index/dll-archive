// Compiled Lua cache (0.9.53, setting luacache; pure logic, tested by
// tests/test_luacache.cpp against stock Lua 5.0). Used by perf_luacache.cpp.
//
// Every login and /reload the client compiles every addon file again: about
// 1.8 s of a 7 s UI load (pfQuest's databases alone 1.1 s), measured with the
// UI load timer. Lua 5.0 loads a precompiled chunk about 30 times faster than
// it compiles the text (stock 5.0: 148 ms -> 4.4 ms for a 7.6 MB file). The
// client still has luaU_undump (0x6FEC00, which checks the code with
// luaG_checkcode) but never reaches it: its luaD_protectedparser (0x6F6A00)
// ignores lua_load's binary flag and always stores 0, so every chunk goes to
// the text compiler (a bytecode chunk fails with "invalid control char").
// perf_luacache.cpp sets the flag in f_parser (0x6F6A80) only while it loads
// one of its own cache files; addons still cannot load bytecode.
//
// The client has no dumper, so this is stock ldump.c reading the client's
// own compiled function: its Proto / TString / TObject layout is stock 5.0
// on 32-bit (checked in its undump: source +0x20, lineDefined +0x3C, the
// flag bytes +0x44..0x47; lua_gettop: top +8, base +0xC, 16-byte slots).
// The bytes written are the client's own compile, so no compiler can differ.
//
// sameProto compares two loaded functions field by field (code, constants,
// lines, locals, upvalue names, nested functions), so a cache file is kept
// only when loading it back gives the same function as the compile.
#pragma once

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace luacache {

// --- Stock Lua 5.0 layout (32-bit) ---------------------------------------------------
namespace off {
constexpr uint32_t L_TOP = 0x08;
constexpr uint32_t CL_ISC = 0x06, CL_P = 0x0C;
constexpr uint32_t P_K = 0x08, P_CODE = 0x0C, P_P = 0x10, P_LINEINFO = 0x14, P_LOCVARS = 0x18,
                   P_UPVALUES = 0x1C, P_SOURCE = 0x20, P_SIZEUPVALUES = 0x24, P_SIZEK = 0x28,
                   P_SIZECODE = 0x2C, P_SIZELINEINFO = 0x30, P_SIZEP = 0x34, P_SIZELOCVARS = 0x38,
                   P_LINEDEFINED = 0x3C, P_NUPS = 0x44, P_NUMPARAMS = 0x45, P_ISVARARG = 0x46,
                   P_MAXSTACK = 0x47;
constexpr uint32_t TS_LEN = 0x0C, TS_DATA = 0x10;
constexpr uint32_t TOBJ_SIZE = 16, TOBJ_VALUE = 8;
constexpr uint32_t LOCVAR_SIZE = 12;
} // namespace off

constexpr int T_NIL = 0, T_NUMBER = 3, T_STRING = 4, T_FUNCTION = 6;

template <class T> inline T rd(const void *base, uint32_t o) {
    T v;
    memcpy(&v, (const uint8_t *)base + o, sizeof v);
    return v;
}

// The Proto of the Lua function on top of the stack, or null.
inline const void *topProto(const void *L) {
    const uint8_t *top = rd<const uint8_t *>(L, off::L_TOP);
    const uint8_t *o = top - off::TOBJ_SIZE;
    if (rd<int>(o, 0) != T_FUNCTION) return nullptr;
    const void *cl = rd<const void *>(o, off::TOBJ_VALUE);
    if (!cl || rd<uint8_t>(cl, off::CL_ISC)) return nullptr;
    return rd<const void *>(cl, off::CL_P);
}

// Growable output buffer (malloc).
struct Buf {
    uint8_t *p = nullptr;
    size_t n = 0, cap = 0;
    bool failed = false;
    void put(const void *b, size_t k) {
        if (failed) return;
        if (n + k > cap) {
            size_t c = cap ? cap * 2 : 65536;
            while (c < n + k) c *= 2;
            uint8_t *q = (uint8_t *)realloc(p, c);
            if (!q) {
                failed = true;
                return;
            }
            p = q, cap = c;
        }
        memcpy(p + n, b, k);
        n += k;
    }
    void release() {
        free(p);
        p = nullptr;
        n = cap = 0;
    }
};

namespace detail {
inline void byte(Buf &b, int v) {
    char x = (char)v;
    b.put(&x, 1);
}
inline void i32(Buf &b, int v) { b.put(&v, 4); }
inline void str(Buf &b, const void *ts) {
    if (!ts) {
        i32(b, 0);
        return;
    }
    uint32_t size = rd<uint32_t>(ts, off::TS_LEN) + 1; // with the trailing '\0'
    i32(b, (int)size);
    b.put((const uint8_t *)ts + off::TS_DATA, size);
}
inline bool function(Buf &b, const void *f, const void *parentSource, int depth) {
    if (depth > 200) return false;
    const void *source = rd<const void *>(f, off::P_SOURCE);
    str(b, source == parentSource ? nullptr : source);
    i32(b, rd<int>(f, off::P_LINEDEFINED));
    byte(b, rd<uint8_t>(f, off::P_NUPS));
    byte(b, rd<uint8_t>(f, off::P_NUMPARAMS));
    byte(b, rd<uint8_t>(f, off::P_ISVARARG));
    byte(b, rd<uint8_t>(f, off::P_MAXSTACK));
    int n = rd<int>(f, off::P_SIZELINEINFO);
    i32(b, n);
    b.put(rd<const void *>(f, off::P_LINEINFO), (size_t)n * 4);
    n = rd<int>(f, off::P_SIZELOCVARS);
    i32(b, n);
    const uint8_t *lv = rd<const uint8_t *>(f, off::P_LOCVARS);
    for (int i = 0; i < n; i++) {
        const uint8_t *v = lv + (size_t)i * off::LOCVAR_SIZE;
        str(b, rd<const void *>(v, 0));
        i32(b, rd<int>(v, 4));
        i32(b, rd<int>(v, 8));
    }
    n = rd<int>(f, off::P_SIZEUPVALUES);
    i32(b, n);
    const uint8_t *uv = rd<const uint8_t *>(f, off::P_UPVALUES);
    for (int i = 0; i < n; i++) str(b, rd<const void *>(uv, (uint32_t)i * 4));
    n = rd<int>(f, off::P_SIZEK);
    i32(b, n);
    const uint8_t *k = rd<const uint8_t *>(f, off::P_K);
    for (int i = 0; i < n; i++) {
        const uint8_t *o = k + (size_t)i * off::TOBJ_SIZE;
        int t = rd<int>(o, 0);
        byte(b, t);
        if (t == T_NUMBER) b.put(o + off::TOBJ_VALUE, 8);
        else if (t == T_STRING) str(b, rd<const void *>(o, off::TOBJ_VALUE));
        else if (t != T_NIL) return false; // cannot happen in a 5.0 compile
    }
    n = rd<int>(f, off::P_SIZEP);
    i32(b, n);
    const uint8_t *pp = rd<const uint8_t *>(f, off::P_P);
    for (int i = 0; i < n; i++)
        if (!function(b, rd<const void *>(pp, (uint32_t)i * 4), source, depth + 1)) return false;
    n = rd<int>(f, off::P_SIZECODE);
    i32(b, n);
    b.put(rd<const void *>(f, off::P_CODE), (size_t)n * 4);
    return !b.failed;
}
} // namespace detail

// luaU_dump: the precompiled chunk of function f (stock 5.0 format).
inline bool dump(const void *f, Buf &b) {
    static const uint8_t head[] = {0x1B, 'L', 'u', 'a', 0x50, 1, 4, 4, 4, 6, 8, 9, 9, 8};
    b.put(head, sizeof head);
    double test = 3.14159265358979323846E7;
    b.put(&test, 8);
    return detail::function(b, f, nullptr, 0);
}

namespace detail {
inline bool sameStr(const void *a, const void *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    uint32_t n = rd<uint32_t>(a, off::TS_LEN);
    return n == rd<uint32_t>(b, off::TS_LEN) &&
           memcmp((const uint8_t *)a + off::TS_DATA, (const uint8_t *)b + off::TS_DATA, n) == 0;
}
} // namespace detail

// Same function: every field the dump carries.
inline bool sameProto(const void *a, const void *b, int depth = 0) {
    using namespace detail;
    if (depth > 200) return false;
    static const uint32_t ints[] = {off::P_SIZEUPVALUES, off::P_SIZEK, off::P_SIZECODE, off::P_SIZELINEINFO,
                                    off::P_SIZEP, off::P_SIZELOCVARS, off::P_LINEDEFINED};
    for (uint32_t o : ints)
        if (rd<int>(a, o) != rd<int>(b, o)) return false;
    if (rd<uint32_t>(a, off::P_NUPS) != rd<uint32_t>(b, off::P_NUPS)) return false; // the four flag bytes
    if (!sameStr(rd<const void *>(a, off::P_SOURCE), rd<const void *>(b, off::P_SOURCE))) return false;
    int ncode = rd<int>(a, off::P_SIZECODE), nline = rd<int>(a, off::P_SIZELINEINFO);
    if (ncode && memcmp(rd<const void *>(a, off::P_CODE), rd<const void *>(b, off::P_CODE), (size_t)ncode * 4)) return false;
    if (nline && memcmp(rd<const void *>(a, off::P_LINEINFO), rd<const void *>(b, off::P_LINEINFO), (size_t)nline * 4))
        return false;
    const uint8_t *ka = rd<const uint8_t *>(a, off::P_K), *kb = rd<const uint8_t *>(b, off::P_K);
    for (int i = 0, n = rd<int>(a, off::P_SIZEK); i < n; i++) {
        const uint8_t *x = ka + (size_t)i * off::TOBJ_SIZE, *y = kb + (size_t)i * off::TOBJ_SIZE;
        int t = rd<int>(x, 0);
        if (t != rd<int>(y, 0)) return false;
        if (t == T_NUMBER && memcmp(x + off::TOBJ_VALUE, y + off::TOBJ_VALUE, 8)) return false;
        if (t == T_STRING && !sameStr(rd<const void *>(x, off::TOBJ_VALUE), rd<const void *>(y, off::TOBJ_VALUE)))
            return false;
    }
    const uint8_t *la = rd<const uint8_t *>(a, off::P_LOCVARS), *lb = rd<const uint8_t *>(b, off::P_LOCVARS);
    for (int i = 0, n = rd<int>(a, off::P_SIZELOCVARS); i < n; i++) {
        const uint8_t *x = la + (size_t)i * off::LOCVAR_SIZE, *y = lb + (size_t)i * off::LOCVAR_SIZE;
        if (!sameStr(rd<const void *>(x, 0), rd<const void *>(y, 0)) || memcmp(x + 4, y + 4, 8)) return false;
    }
    const uint8_t *ua = rd<const uint8_t *>(a, off::P_UPVALUES), *ub = rd<const uint8_t *>(b, off::P_UPVALUES);
    for (int i = 0, n = rd<int>(a, off::P_SIZEUPVALUES); i < n; i++)
        if (!sameStr(rd<const void *>(ua, (uint32_t)i * 4), rd<const void *>(ub, (uint32_t)i * 4))) return false;
    const uint8_t *pa = rd<const uint8_t *>(a, off::P_P), *pb = rd<const uint8_t *>(b, off::P_P);
    for (int i = 0, n = rd<int>(a, off::P_SIZEP); i < n; i++)
        if (!sameProto(rd<const void *>(pa, (uint32_t)i * 4), rd<const void *>(pb, (uint32_t)i * 4), depth + 1))
            return false;
    return true;
}

// --- Cache key and file -----------------------------------------------------------------
inline uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 0x9E3779B97F4A7C15ull;
    return h ^ (h >> 29);
}

// Content, size and chunk name (the name ends up in the bytecode).
inline uint64_t key(const void *data, size_t n, const char *name) {
    uint64_t h = 0x243F6A8885A308D3ull ^ n;
    const uint8_t *p = (const uint8_t *)data;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        memcpy(&v, p + i, 8);
        h = mix(h, v);
    }
    uint64_t tail = 0;
    memcpy(&tail, p + i, n - i);
    h = mix(h, tail ^ ((uint64_t)(n - i) << 56));
    for (const char *s = name; *s; s++) {
        char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s == '/' ? '\\' : *s;
        h = mix(h, (uint8_t)c);
    }
    return h ? h : 1;
}

struct FileHeader {
    char magic[4];    // "DPLC"
    uint32_t version; // FILE_VERSION
    uint64_t key;
    uint32_t srcSize, bcSize;
};
constexpr uint32_t FILE_VERSION = 1;

inline void makeHeader(FileHeader &h, uint64_t k, uint32_t src, uint32_t bc) {
    memcpy(h.magic, "DPLC", 4);
    h.version = FILE_VERSION;
    h.key = k;
    h.srcSize = src;
    h.bcSize = bc;
}

// A cache file's bytes are usable for this source: header and size match.
inline bool headerOk(const void *file, size_t n, uint64_t k, uint32_t src) {
    if (n < sizeof(FileHeader)) return false;
    FileHeader h;
    memcpy(&h, file, sizeof h);
    return memcmp(h.magic, "DPLC", 4) == 0 && h.version == FILE_VERSION && h.key == k && h.srcSize == src &&
           (size_t)h.bcSize == n - sizeof h && h.bcSize > 4 && memcmp((const uint8_t *)file + sizeof h, "\x1BLua", 4) == 0;
}

// Which chunks are cached: files named "@<path>" of at least minSize bytes,
// not SavedVariables (WTF\..., rewritten every session) and not already binary.
inline bool cacheable(const char *buf, size_t n, const char *name, size_t minSize) {
    if (!name || name[0] != '@' || n < minSize || !buf || (uint8_t)buf[0] == 0x1B) return false;
    const char *p = name + 1;
    const char *w = "wtf\\";
    for (int i = 0; i < 4; i++) {
        char c = p[i] >= 'A' && p[i] <= 'Z' ? (char)(p[i] + 32) : p[i] == '/' ? '\\' : p[i];
        if (c != w[i]) return true;
    }
    return false;
}

} // namespace luacache
