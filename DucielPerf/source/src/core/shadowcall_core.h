// Shadow calls: differential testing of a replacement for a client function
// (docs/shadowcall.md; the safety net of docs/wow-1.12-performance-horizons.md
// 4.2 and 5.4). Pure logic, no Windows calls; tested by tests/test_shadowcall.cpp.
// The DLL side (diff log, settings, hooks, Lua) is shadowcall.h / shadowcall.cpp.
//
// A target is a hooked client function with a replacement of the same
// signature. Its detour is one line that calls shadow::call<Declare>(target,
// args...). By mode:
//
//   OFF    the hook is disabled (client bytes restored): costs nothing;
//   ON     the replacement runs instead of the client's function;
//   CHECK  the client's function runs; every Nth call, both run on the same
//          inputs and their outputs are compared (below). The game always
//          keeps the client's result, so CHECK never changes behaviour.
//
// A checked call:
//   1. Declare(regions, args...) lists the memory the function reads and
//      writes (pointer, size, typed fields), per call, from its arguments;
//   2. those regions are copied (the inputs);
//   3. the replacement runs, its regions are copied (its outputs);
//   4. the inputs are put back, the client's function runs, its regions are
//      copied (the reference outputs, left in place for the game);
//   5. return values and every region are compared: typed fields within their
//      tolerance (bit-exact by default), bytes no field covers bit-exact;
//      kind SKIP excludes bytes (padding, scratch). A region the function only
//      reads is still compared: a replacement that writes to it is caught.
//   6. a mismatching call is counted; the first `log_max` ones are written to
//      the sink with the arguments, the inputs and every difference.
//
// Limits (by design, for leaf functions): memory outside the declared regions
// is neither restored nor compared, so the replacement must not write there;
// the function must not have other side effects (calls into the engine,
// globals) unless they are declared as regions. Regions must not overlap.
// A call that arrives while a check is running (recursion, another thread)
// runs the client's function unchecked.
#pragma once

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <type_traits>

namespace shadow {

// --- Declared memory ----------------------------------------------------------------------
enum Kind : uint8_t { K_U8, K_U16, K_U32, K_I32, K_U64, K_F32, K_F64, K_SKIP };

inline uint32_t kindSize(uint8_t k) {
    switch (k) {
    case K_U16: return 2;
    case K_U32: case K_I32: case K_F32: return 4;
    case K_U64: case K_F64: return 8;
    default: return 1; // K_U8, K_SKIP (count = bytes)
    }
}

// `count` consecutive values of one kind at `offset` in an element. Floats
// match when the bits are equal, or |a - b| <= abs_eps, or they are at most
// max_ulps apart; abs_eps = max_ulps = 0 is bit-exact (+0 != -0, NaN payloads
// must match). With a tolerance, any NaN matches any NaN and +0 matches -0.
struct Field {
    const char *name;
    uint32_t offset;
    uint16_t count;
    uint8_t kind;
    uint32_t max_ulps;
    double abs_eps;
};
constexpr Field f32(const char *n, uint32_t off, uint16_t count = 1, uint32_t ulps = 0, double eps = 0) {
    return {n, off, count, K_F32, ulps, eps};
}
constexpr Field f64(const char *n, uint32_t off, uint16_t count = 1, uint32_t ulps = 0, double eps = 0) {
    return {n, off, count, K_F64, ulps, eps};
}
constexpr Field u8(const char *n, uint32_t off, uint16_t count = 1) { return {n, off, count, K_U8, 0, 0}; }
constexpr Field u16(const char *n, uint32_t off, uint16_t count = 1) { return {n, off, count, K_U16, 0, 0}; }
constexpr Field u32(const char *n, uint32_t off, uint16_t count = 1) { return {n, off, count, K_U32, 0, 0}; }
constexpr Field i32(const char *n, uint32_t off, uint16_t count = 1) { return {n, off, count, K_I32, 0, 0}; }
constexpr Field u64(const char *n, uint32_t off, uint16_t count = 1) { return {n, off, count, K_U64, 0, 0}; }
constexpr Field skip(const char *n, uint32_t off, uint16_t bytes) { return {n, off, bytes, K_SKIP, 0, 0}; }

// size bytes at ptr. stride > 0: an array of size / stride elements, each
// described by the same fields (offsets inside the element).
struct Region {
    const char *name;
    uint8_t *ptr;
    uint32_t size;
    uint32_t stride;
    const Field *fields;
    uint16_t nfields;
};

constexpr int MAX_REGIONS = 8;
struct Regions {
    Region r[MAX_REGIONS];
    int n = 0;
    bool overflow = false;
    // A null pointer or empty region is left out (a function that accepts a null output).
    // Fields from a pointer and a count (another name than add: an array argument must
    // never decay into this one, which would take a stride for the count).
    void addN(const char *name, const void *p, uint32_t size, const Field *f, int nf, uint32_t stride = 0) {
        if (!p || !size) return;
        if (n == MAX_REGIONS) {
            overflow = true;
            return;
        }
        r[n++] = {name, (uint8_t *)p, size, stride, f, (uint16_t)nf};
    }
    template <size_t N>
    void add(const char *name, const void *p, uint32_t size, const Field (&f)[N], uint32_t stride = 0) {
        addN(name, p, size, f, (int)N, stride);
    }
    // Raw bytes, compared bit-exact.
    void add(const char *name, const void *p, uint32_t size) { addN(name, p, size, nullptr, 0, 0); }
    uint32_t total() const {
        uint32_t t = 0;
        for (int i = 0; i < n; i++) t += r[i].size;
        return t;
    }
    void save(uint8_t *dst) const {
        for (int i = 0; i < n; i++) memcpy(dst, r[i].ptr, r[i].size), dst += r[i].size;
    }
    void restore(const uint8_t *src) const {
        for (int i = 0; i < n; i++) memcpy(r[i].ptr, src, r[i].size), src += r[i].size;
    }
};

// --- Comparison -----------------------------------------------------------------------------
// Distance in representable values (ulps) between two floats of one format,
// across zero; saturates at 0xFFFFFFFF. Meaningless for NaN (callers check).
inline uint32_t ulps32(uint32_t a, uint32_t b) {
    int64_t x = (a & 0x80000000u) ? -(int64_t)(a & 0x7FFFFFFFu) : (int64_t)a;
    int64_t y = (b & 0x80000000u) ? -(int64_t)(b & 0x7FFFFFFFu) : (int64_t)b;
    int64_t d = x > y ? x - y : y - x;
    return d > 0xFFFFFFFFll ? 0xFFFFFFFFu : (uint32_t)d;
}
inline uint32_t ulps64(uint64_t a, uint64_t b) {
    const uint64_t s = 0x8000000000000000ull;
    // As signed magnitudes in long double-free arithmetic: compare on the same side, else add.
    uint64_t ma = a & ~s, mb = b & ~s, d;
    if ((a & s) == (b & s)) d = ma > mb ? ma - mb : mb - ma;
    else d = ma + mb; // across zero (cannot overflow: both < 2^63)
    return d > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)d;
}
inline bool isNan32(uint32_t b) { return (b & 0x7F800000u) == 0x7F800000u && (b & 0x007FFFFFu); }
inline bool isNan64(uint64_t b) {
    return (b & 0x7FF0000000000000ull) == 0x7FF0000000000000ull && (b & 0x000FFFFFFFFFFFFFull);
}
inline double asF32(uint32_t b) {
    float f;
    memcpy(&f, &b, 4);
    return f;
}
inline double asF64(uint64_t b) {
    double f;
    memcpy(&f, &b, 8);
    return f;
}

// One value that differs: region.field[index] of element elem (strided regions),
// or loose bytes (field == nullptr: `count` bytes at byte_off, kind K_U8).
struct Diff {
    const char *region;
    const char *field;
    uint32_t elem, index, byte_off, count;
    uint8_t kind;
    uint8_t arr; // 1: element of a strided region, 2: value of a field with count > 1
    uint64_t a, b; // bits (loose bytes: the first 8, little-endian)
    double abs;
    uint32_t ulps;
};

constexpr int MAX_DIFFS = 12;
struct Compare {
    Diff d[MAX_DIFFS];
    int nd = 0;          // kept (the first MAX_DIFFS)
    uint32_t total = 0;  // values that differ
    uint32_t compared = 0;
    bool inexact = false; // some float matched only through its tolerance
    uint32_t worst_ulps = 0;
    double worst_abs = 0;

    void add(const Diff &x) {
        total++;
        if (nd < MAX_DIFFS) d[nd++] = x;
    }
    // One value; true when it matches. a = reference (client), b = replacement.
    bool value(uint8_t kind, uint64_t a, uint64_t b, uint32_t max_ulps, double abs_eps, Diff ctx) {
        compared++;
        if (kind == K_SKIP) return true;
        double abs = 0;
        uint32_t u = 0;
        bool ok = a == b;
        if (kind == K_F32 || kind == K_F64) {
            bool na = kind == K_F32 ? isNan32((uint32_t)a) : isNan64(a);
            bool nb = kind == K_F32 ? isNan32((uint32_t)b) : isNan64(b);
            bool tol = max_ulps || abs_eps > 0;
            if (na || nb) {
                ok = ok || (tol && na && nb);
                u = (na && nb) ? 0 : 0xFFFFFFFFu;
            } else {
                double fa = kind == K_F32 ? asF32((uint32_t)a) : asF64(a);
                double fb = kind == K_F32 ? asF32((uint32_t)b) : asF64(b);
                abs = fa > fb ? fa - fb : fb - fa;
                if (abs != abs) abs = 1e300; // inf - inf
                u = kind == K_F32 ? ulps32((uint32_t)a, (uint32_t)b) : ulps64(a, b);
                if (!ok && tol && (u <= max_ulps || abs <= abs_eps)) {
                    ok = true;
                    inexact = true;
                }
                if (u > worst_ulps) worst_ulps = u;
                if (abs > worst_abs) worst_abs = abs;
            }
        }
        if (!ok) {
            ctx.kind = kind, ctx.a = a, ctx.b = b, ctx.abs = abs, ctx.ulps = u, ctx.count = 1;
            add(ctx);
        }
        return ok;
    }
};

inline uint64_t loadBits(const uint8_t *p, uint8_t kind) {
    uint64_t v = 0;
    memcpy(&v, p, kindSize(kind));
    if (kind == K_I32) v = (uint64_t)(int64_t)(int32_t)(uint32_t)v;
    return v;
}

// Byte i of an element covered by a field (fields and SKIP)?
inline bool covered(const Region &r, uint32_t i) {
    for (int f = 0; f < r.nfields; f++) {
        const Field &x = r.fields[f];
        if (i >= x.offset && i < x.offset + (uint32_t)x.count * kindSize(x.kind)) return true;
    }
    return false;
}

// a = the client's copy of region r, b = the replacement's.
inline void compareRegion(const Region &r, const uint8_t *a, const uint8_t *b, Compare &c) {
    uint32_t stride = r.stride ? r.stride : r.size;
    uint32_t elems = r.size / stride;
    for (uint32_t e = 0; e < elems; e++) {
        const uint8_t *ea = a + e * stride, *eb = b + e * stride;
        for (int f = 0; f < r.nfields; f++) {
            const Field &x = r.fields[f];
            if (x.kind == K_SKIP) continue;
            uint32_t ks = kindSize(x.kind);
            for (uint32_t k = 0; k < x.count; k++) {
                uint32_t off = x.offset + k * ks;
                if (off + ks > stride) break;
                Diff ctx = {r.name, x.name, e, k, e * stride + off, 1, x.kind, (uint8_t)((r.stride != 0) | (x.count > 1) << 1), 0, 0, 0, 0};
                c.value(x.kind, loadBits(ea + off, x.kind), loadBits(eb + off, x.kind), x.max_ulps, x.abs_eps, ctx);
            }
        }
        // Bytes no field covers: bit-exact, one Diff per run of differing bytes.
        for (uint32_t i = 0; i < stride;) {
            if (ea[i] == eb[i] || covered(r, i)) {
                i++;
                continue;
            }
            uint32_t j = i;
            while (j < stride && ea[j] != eb[j] && !covered(r, j)) j++;
            Diff x = {r.name, nullptr, e, 0, e * stride + i, j - i, K_U8, (uint8_t)(r.stride != 0), 0, 0, 0, 0};
            memcpy(&x.a, ea + i, j - i < 8 ? j - i : 8);
            memcpy(&x.b, eb + i, j - i < 8 ? j - i : 8);
            c.add(x);
            i = j;
        }
        // The last bytes of a region whose size is not a multiple of the stride.
        if (e + 1 == elems && elems * stride < r.size) {
            for (uint32_t i = elems * stride; i < r.size; i++)
                if (a[i] != b[i]) {
                    Diff x = {r.name, nullptr, e, 0, i, 1, K_U8, 0, a[i], b[i], 0, 0};
                    c.add(x);
                }
        }
    }
}

// The return value as a Compare entry ("return").
template <typename R> inline void compareReturn(const R &a, const R &b, uint32_t ulps, double eps, Compare &c) {
    static_assert(std::is_trivially_copyable<R>::value, "return value must be trivially copyable");
    Diff ctx = {"return", "", 0, 0, 0, 1, 0, 0, 0, 0, 0, 0};
    if constexpr (std::is_same<R, float>::value || std::is_same<R, double>::value) {
        uint64_t x = 0, y = 0;
        memcpy(&x, &a, sizeof a), memcpy(&y, &b, sizeof b);
        c.value(sizeof(R) == 4 ? K_F32 : K_F64, x, y, ulps, eps, ctx);
    } else if constexpr (sizeof(R) <= 8) {
        uint64_t x = 0, y = 0;
        memcpy(&x, &a, sizeof a), memcpy(&y, &b, sizeof b);
        c.value(sizeof(R) == 8 ? K_U64 : K_U32, x, y, 0, 0, ctx);
    } else {
        const uint8_t *pa = (const uint8_t *)&a, *pb = (const uint8_t *)&b;
        Region r = {"return", nullptr, (uint32_t)sizeof(R), 0, nullptr, 0};
        compareRegion(r, pa, pb, c);
    }
}

// --- FPU state ------------------------------------------------------------------------------
struct Fpu {
    uint16_t cw;    // x87 control word
    uint32_t mxcsr; // SSE control bits (the sticky exception flags, bits 0-5, masked out)
};
inline Fpu readFpu() {
    Fpu f = {0, 0};
#if defined(__i386__) || defined(__x86_64__)
    __asm__ __volatile__("fnstcw %0" : "=m"(f.cw));
    __asm__ __volatile__("stmxcsr %0" : "=m"(f.mxcsr));
    f.mxcsr &= ~0x3Fu;
#endif
    return f;
}
// "0x027F (53-bit, nearest)"; precision bits 8-9, rounding 10-11.
inline const char *cwPrecision(uint16_t cw) {
    static const char *const p[4] = {"24-bit", "reserved", "53-bit", "64-bit"};
    return p[(cw >> 8) & 3];
}
inline const char *cwRounding(uint16_t cw) {
    static const char *const r[4] = {"nearest", "down", "up", "toward zero"};
    return r[(cw >> 10) & 3];
}

// --- Text -----------------------------------------------------------------------------------
struct Out {
    char *p;
    size_t left;
    void f(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        if (left <= 1) return;
        va_list ap;
        va_start(ap, fmt);
        int n = vsnprintf(p, left, fmt, ap);
        va_end(ap);
        if (n < 0) return;
        size_t m = (size_t)n < left ? (size_t)n : left - 1;
        p += m, left -= m;
    }
};

inline void putValue(Out &o, uint8_t kind, uint64_t v) {
    switch (kind) {
    case K_F32: o.f("%.9g (0x%08X)", asF32((uint32_t)v), (unsigned)v); break;
    case K_F64: o.f("%.17g (0x%016llX)", asF64(v), (unsigned long long)v); break;
    case K_I32: o.f("%d (0x%08X)", (int)(int64_t)v, (unsigned)(uint32_t)v); break;
    case K_U64: o.f("%llu (0x%llX)", (unsigned long long)v, (unsigned long long)v); break;
    default: o.f("%u (0x%X)", (unsigned)v, (unsigned)v); break;
    }
}

inline void putHex(Out &o, const uint8_t *p, uint32_t n, uint32_t max) {
    for (uint32_t i = 0; i < n && i < max; i++) o.f("%s%02X", i ? " " : "", p[i]);
    if (n > max) o.f(" ... (%u bytes)", n);
}

// A region's values before the call (the inputs): fields by name, other bytes in hex.
inline void putRegion(Out &o, const Region &r, const uint8_t *bytes) {
    o.f("  in %s @0x%08X, %u bytes\n", r.name, (unsigned)(uintptr_t)r.ptr, r.size);
    if (!r.nfields) {
        o.f("    ");
        putHex(o, bytes, r.size, 64);
        o.f("\n");
        return;
    }
    uint32_t stride = r.stride ? r.stride : r.size;
    uint32_t elems = r.size / stride, shown = elems < 4 ? elems : 4;
    for (uint32_t e = 0; e < shown; e++) {
        const uint8_t *eb = bytes + e * stride;
        for (int f = 0; f < r.nfields; f++) {
            const Field &x = r.fields[f];
            if (x.kind == K_SKIP) continue;
            uint32_t ks = kindSize(x.kind);
            for (uint32_t k = 0; k < x.count && k < 16 && x.offset + (k + 1) * ks <= stride; k++) {
                o.f("    ");
                if (elems > 1) o.f("[%u].", e);
                if (x.count > 1) o.f("%s[%u] = ", x.name, k);
                else o.f("%s = ", x.name);
                putValue(o, x.kind, loadBits(eb + x.offset + k * ks, x.kind));
                o.f("\n");
            }
        }
    }
    if (elems > shown) o.f("    ... %u elements\n", elems);
}

inline void putDiff(Out &o, const Diff &d) {
    if (!d.field) {
        o.f("    %s +0x%X (%u bytes not in a field): ", d.region, d.byte_off, d.count);
        uint8_t a[8], b[8];
        memcpy(a, &d.a, 8), memcpy(b, &d.b, 8);
        putHex(o, a, d.count < 8 ? d.count : 8, 8);
        o.f(" vs ");
        putHex(o, b, d.count < 8 ? d.count : 8, 8);
        o.f("\n");
        return;
    }
    o.f("    %s", d.region);
    if (strcmp(d.region, "return") != 0) {
        if (d.arr & 1) o.f("[%u]", d.elem);
        o.f(".%s", d.field);
        if (d.arr & 2) o.f("[%u]", d.index);
    }
    o.f(": ");
    putValue(o, d.kind, d.a);
    o.f(" vs ");
    putValue(o, d.kind, d.b);
    if (d.kind == K_F32 || d.kind == K_F64) {
        if (d.ulps == 0xFFFFFFFFu) o.f(", NaN on one side or >= 2^32 ulps");
        else o.f(", |d| %.3g, %u ulps", d.abs, d.ulps);
    }
    o.f("\n");
}

template <typename T> inline void putArg(Out &o, const T &v) {
    if constexpr (std::is_floating_point<T>::value) {
        o.f("%.9g", (double)v);
    } else if constexpr (std::is_pointer<T>::value) {
        o.f("0x%08X", (unsigned)(uintptr_t)v);
    } else if constexpr (std::is_integral<T>::value || std::is_enum<T>::value) {
        o.f("0x%llX", (unsigned long long)(uint64_t)v);
    } else {
        o.f("{");
        putHex(o, (const uint8_t *)&v, (uint32_t)sizeof v, 32);
        o.f("}");
    }
}

// --- Targets -------------------------------------------------------------------------------
enum Mode : uint8_t { OFF, ON, CHECK };

// Receives whole multi-line texts (reports, first-check notes).
struct Sink {
    void (*write)(void *ctx, const char *text);
    void *ctx;
};

struct Stats {
    uint64_t seen;            // calls through the detour in CHECK mode
    uint32_t checked;         // both functions run and compared
    uint32_t bitexact;        // checked, every value bit-exact
    uint32_t within;          // checked, matched thanks to a tolerance
    uint32_t mismatches;      // checked calls with at least one difference
    uint32_t values_differ;   // differing values over all mismatching calls
    uint32_t skipped_busy;    // a check was running (recursion, another thread)
    uint32_t skipped_size;    // regions larger than the scratch buffer
    uint32_t skipped_regions; // more than MAX_REGIONS declared
    uint32_t logged;          // mismatches written in detail
    uint32_t worst_ulps;      // over every compared float, matches included
    double worst_abs;
    uint16_t cw_first, cw_last;
    uint32_t mxcsr_first;
    uint32_t cw_changes;      // the x87 control word differed from the previous check
};

struct TargetBase {
    const char *name;
    volatile uint8_t mode;
    uint32_t every;     // CHECK: one call in `every` is checked
    uint32_t countdown; // calls until the next check
    uint32_t log_max;   // mismatches written in detail
    uint32_t ret_ulps;  // tolerance of a float return value
    double ret_eps;
    uint8_t *scratch;   // 3 x the declared bytes of one call
    uint32_t scratch_cap;
    Sink sink;
    volatile long busy;
    Stats st;
};

template <typename Fn> struct Target : TargetBase {
    Fn orig; // the client's function (MinHook trampoline)
    Fn repl;
};

inline void setEvery(TargetBase &t, uint32_t every) {
    t.every = every ? every : 1;
    t.countdown = t.every;
}

// The whole report of one mismatching call (or the first check's note).
template <typename... A>
inline void report(TargetBase &t, const Regions &rg, const uint8_t *pre, const Compare &c, Fpu fpu,
                   const A &...a) {
    if (!t.sink.write) return;
    char buf[8192];
    Out o = {buf, sizeof buf};
    o.f("%s: MISMATCH at check %u (call %llu): %u of %u values differ; x87 CW 0x%04X (%s, %s), MXCSR 0x%04X\n",
        t.name, t.st.checked, (unsigned long long)t.st.seen, c.total, c.compared, fpu.cw, cwPrecision(fpu.cw),
        cwRounding(fpu.cw), fpu.mxcsr);
    o.f("  args:");
    int i = 0;
    ((o.f("%s", i++ ? ", " : " "), putArg(o, a)), ...);
    o.f("\n");
    const uint8_t *p = pre;
    for (int r = 0; r < rg.n; r++) {
        putRegion(o, rg.r[r], p);
        p += rg.r[r].size;
    }
    o.f("  differences (client vs replacement):\n");
    for (int d = 0; d < c.nd; d++) putDiff(o, c.d[d]);
    if (c.total > (uint32_t)c.nd) o.f("    ... %u more\n", c.total - c.nd);
    t.sink.write(t.sink.ctx, buf);
}

namespace detail {

inline void account(TargetBase &t, const Compare &c, Fpu fpu) {
    Stats &s = t.st;
    if (s.checked == 0) {
        s.cw_first = s.cw_last = fpu.cw;
        s.mxcsr_first = fpu.mxcsr;
    } else if (fpu.cw != s.cw_last) {
        s.cw_changes++;
        s.cw_last = fpu.cw;
    }
    s.checked++;
    if (c.worst_ulps > s.worst_ulps) s.worst_ulps = c.worst_ulps;
    if (c.worst_abs > s.worst_abs) s.worst_abs = c.worst_abs;
    if (c.total) s.mismatches++, s.values_differ += c.total;
    else if (c.inexact) s.within++;
    else s.bitexact++;
}

inline void firstNote(TargetBase &t, Fpu fpu) {
    if (!t.sink.write) return;
    char buf[256];
    snprintf(buf, sizeof buf, "%s: first check (one call in %u); x87 CW 0x%04X (%s, %s), MXCSR 0x%04X\n", t.name,
             t.every, fpu.cw, cwPrecision(fpu.cw), cwRounding(fpu.cw), fpu.mxcsr);
    t.sink.write(t.sink.ctx, buf);
}

template <auto Declare, typename Fn, typename... A>
__attribute__((noinline)) auto checkCall(Target<Fn> &t, A... a) -> decltype(t.orig(a...)) {
    using R = decltype(t.orig(a...));
    if (__atomic_exchange_n(&t.busy, 1, __ATOMIC_ACQUIRE)) {
        t.st.skipped_busy++;
        return t.orig(a...);
    }
    struct Release {
        volatile long *b;
        ~Release() { __atomic_store_n(b, 0, __ATOMIC_RELEASE); }
    } release{&t.busy};

    Regions rg;
    Declare(rg, a...);
    if (rg.overflow) {
        t.st.skipped_regions++;
        return t.orig(a...);
    }
    const uint32_t total = rg.total();
    if ((uint64_t)total * 3 > t.scratch_cap) {
        t.st.skipped_size++;
        return t.orig(a...);
    }
    uint8_t *pre = t.scratch, *out_r = pre + total, *out_c = out_r + total;
    rg.save(pre);
    const Fpu fpu = readFpu();
    if (t.st.checked == 0) firstNote(t, fpu);
    Compare c;
    if constexpr (std::is_void<R>::value) {
        t.repl(a...);
        rg.save(out_r);
        rg.restore(pre);
        t.orig(a...);
        rg.save(out_c);
        for (int i = 0, off = 0; i < rg.n; off += rg.r[i].size, i++)
            compareRegion(rg.r[i], out_c + off, out_r + off, c);
        account(t, c, fpu);
        if (c.total && t.st.logged < t.log_max) t.st.logged++, report(t, rg, pre, c, fpu, a...);
    } else {
        R rr = t.repl(a...);
        rg.save(out_r);
        rg.restore(pre);
        R rc = t.orig(a...);
        rg.save(out_c);
        compareReturn(rc, rr, t.ret_ulps, t.ret_eps, c);
        for (int i = 0, off = 0; i < rg.n; off += rg.r[i].size, i++)
            compareRegion(rg.r[i], out_c + off, out_r + off, c);
        account(t, c, fpu);
        if (c.total && t.st.logged < t.log_max) t.st.logged++, report(t, rg, pre, c, fpu, a...);
        return rc;
    }
}

} // namespace detail

// The body of a target's detour: return shadow::call<&declare>(g_target, args...);
// Declare: void declare(shadow::Regions &, Args...) with the function's own argument types.
template <auto Declare, typename Fn, typename... A>
inline auto call(Target<Fn> &t, A... a) -> decltype(t.orig(a...)) {
    const uint8_t m = t.mode;
    if (m == ON) return t.repl(a...);
    if (m == CHECK) {
        t.st.seen++;
        if (--t.countdown == 0) {
            t.countdown = t.every;
            return detail::checkCall<Declare>(t, a...);
        }
    }
    return t.orig(a...);
}

} // namespace shadow
