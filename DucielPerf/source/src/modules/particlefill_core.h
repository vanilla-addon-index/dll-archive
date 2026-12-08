// Particle vertex builder (docs/m2-draw.md "Particle vertices"): a port of
// the client's 0x7B3A10 and the per-particle quad builder it calls, 0x7B2A50,
// that writes the same bytes. Shared by the DLL (particlefill.cpp) and
// tests/test_particlefill.cpp, which runs it against the client's own code
// mapped from WoW.exe.
//
//   0x7B3A10  __thiscall(CParticleEmitter2 *e, VertCtx *ctx), called once per
//             emitter by the emitter render 0x7B3D20 (at 0x7B4407) with the
//             locked dynamic vertex buffer in ctx. With flag 0x10 every live
//             particle's view depth goes into a 1-based binary max-heap (globals
//             at 0xCF58C8, count at 0xCF58E4 = 1 when empty: slot 0 is unused),
//             x87 compares, and min(0x4000 / vpp, n) particles come back out in
//             order (0xCF5B60, set by the caller); without the flag, the first
//             0xCF5B60 particles in array order. Each goes through 0x7B2A50.
//             At the end e+0x1C = ctx->count / e+0x9C.
//   0x7B2A50  __thiscall(e, CParticle2 *p, VertCtx *ctx) -> 0 culled, 1 drawn:
//             thinning by a per-slot random table (0xCF58F0), the track values
//             (0x7B9B10: colour, size, texture cells), the view position
//             (0x7BCA80 with the matrix at 0xCF5B68), then a head quad (flag 4:
//             four variants, spin by fsincos or by the axis matrix 0x7BE490)
//             and/or a tail quad (flag 8, along the velocity), 4 vertices each.
//
// Precision: the client runs at x87 control word 0x027F (53-bit, nearest;
// docs/shadowcall.md). Every x87 operation here is a double operation with the
// same operands in the same association order, every fstp dword is a
// conversion to float at the same point, and float operands stay float
// (fmul dword). fsincos and the CRT pow are transcendental: the port uses the
// x87 fsincos itself and calls the client's 0x7B9B10 / 0x7BE490 where they
// occur, so the results are the client's.
//
// The heap: pushing every key and popping them gives the keys in decreasing
// order; only the order of equal keys (and anything with a NaN) depends on the
// heap's shape. The port sorts once and checks for equal neighbours or NaN;
// then (rare) it runs the same heap algorithm on a local array. Either way the
// sequence of particles is the client's. When the heap is not empty on entry
// or fewer particles are popped than pushed (the client leaves the rest in the
// global heap for the next emitter), the port calls the client's function.
#pragma once

#include <emmintrin.h>
#include <stdint.h>
#include <string.h>

#pragma clang fp contract(off)

namespace pfill {

constexpr uintptr_t ADDR_FILL = 0x7B3A10;  // the target
constexpr uintptr_t ADDR_QUAD = 0x7B2A50;  // per particle
constexpr uintptr_t ADDR_TRACK = 0x7B9B10; // track values (called for pow tracks only)
constexpr uintptr_t ADDR_AXISROT = 0x7BE490;
constexpr uintptr_t ADDR_XFORM3 = 0x7BCA80; // point x matrix (with translation)
constexpr uintptr_t ADDR_XFORM4 = 0x7BCB40; // 4-vector x matrix

// The two transforms are hooked by another DLL in some installs (a jmp at the
// entry, seen 30 Nov 2026). Then the port calls them like 0x7B2A50 does, so
// it gets whatever this process computes; untouched, it inlines them.
inline bool g_callXform = false;

// Client data.
constexpr uintptr_t G_VIEW = 0xCF5B68;    // float[16], row-major, rows of 4 (m[r*4+c])
constexpr uintptr_t G_CORNERS = 0xCF5B2C; // float[4][3], per emitter (0x7B41A5)
constexpr uintptr_t G_NORMAL = 0xCF5878;  // float[3]
constexpr uintptr_t G_THIN = 0xCF58F0;    // float[128]
constexpr uintptr_t G_HEAP = 0xCF58C8;    // TSFixedArray-like: +0xC data, +0x1C count
constexpr uintptr_t G_HEAPDATA = 0xCF58D4;
constexpr uintptr_t G_HEAPCOUNT = 0xCF58E4;
constexpr uintptr_t G_POPS = 0xCF5B60;
constexpr uintptr_t G_GXDEV = 0xC0ED38; // CGxDevice*; [dev+0x258] == 1: colour bytes swapped

// Constants the client reads (checked by the DLL before installing).
constexpr uintptr_t C_ONE = 0x7FF9D8;      // 1.0f
constexpr uintptr_t C_ZERO = 0x7FFD74;     // 0.0f
constexpr uintptr_t C_255 = 0x7FFE58;      // 255.0f
constexpr uintptr_t C_512 = 0x8029CC;      // 512.0f (rounding trick)
constexpr uintptr_t C_TAILMIN = 0x80C744;  // 0.000771605f (tail length squared)
constexpr uintptr_t C_099 = 0x808AAC;      // 0.99f
constexpr uintptr_t C_0005 = 0x807A3C;     // 0.005f
constexpr uintptr_t T_CORNER = 0x87D714;   // float[4][2]: (-1,1) (-1,-1) (1,1) (1,-1)
constexpr uintptr_t T_UV = 0x87D734;       // float[4][2]: (0,0) (0,1) (1,0) (1,1)

struct VertCtx {
    uint8_t *ptr[4];  // position, normal, colour, texcoord
    int32_t stride[4];
    uint32_t count;   // vertices written
};

// __thiscall(e, ctx) as __fastcall(e, edx, ctx).
typedef void(__fastcall *FillFn)(uint8_t *e, uint32_t edx, VertCtx *ctx);
typedef int(__fastcall *QuadFn)(uint8_t *e, uint32_t edx, uint8_t *p, VertCtx *ctx);
typedef void(__fastcall *TrackFn)(uint8_t *track, uint32_t edx, float age, float alpha, uint32_t *color,
                                  uint32_t *texA, uint32_t *texB, float *size);
typedef void(__fastcall *AxisRotFn)(float *out, const float *axis, float angle, uint32_t normalize);
typedef void(__fastcall *XformFn)(float *out, const float *v, const float *m); // ecx, edx, one stack arg

// --- Small helpers ---------------------------------------------------------------------
//
// Everything below is compiled for SSE2: double arithmetic is SSE2 scalar
// (no excess precision), (float)d is cvtsd2ss (round to nearest, as fstp dword).

#define PF_SSE __attribute__((target("sse2")))

template <typename T> static inline T rd(uintptr_t a) {
    T v;
    memcpy(&v, (const void *)a, sizeof v);
    return v;
}
template <typename T> static inline T rd(const uint8_t *p, uint32_t off) {
    T v;
    memcpy(&v, p + off, sizeof v);
    return v;
}
static inline float gf(uintptr_t a) { return rd<float>(a); }
static inline float ef(const uint8_t *p, uint32_t off) { return rd<float>(p, off); }
static inline uint32_t eu(const uint8_t *p, uint32_t off) { return rd<uint32_t>(p, off); }
static inline uint32_t fbits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
}
PF_SSE static inline float tof(double d) { return (float)d; }
PF_SSE static inline double D(float f) { return (double)f; }

// x87 compares as the client tests them (unordered counts as "less" in "test ah,1").
PF_SSE static inline bool lessOrUnord(double a, double b) { return !(a >= b); }

// x87 fsincos of a float, stored as floats (transcendental: the instruction itself).
static inline void sincosf87(float a, float *s, float *c) {
    float cs, sn;
    __asm__ volatile("flds %2\n\tfsincos\n\tfstps %0\n\tfstps %1" : "=m"(cs), "=m"(sn) : "m"(a) : "st", "st(1)");
    *s = sn, *c = cs;
}

// What 0x7B2A50 reads that stays the same for a whole emitter, read once.
// Pairs (x, y) / (u, v) are packed doubles: lane by lane the same IEEE
// operations as the client's scalar x87 code, two at a time.
struct Em {
    __m128d cxy[4], cuv[4]; // the client's corner and texcoord tables, per vertex
    __m128d usvs;           // (e+0x10, e+0x14)
    uint8_t *e;
    double one, zero, c255, c512, c099, c0005, tailmin;
    double f1b0, f1b4, f1b8, f1c0, f264, alpha, us, vs;
    float spin, tailLen;
    uint32_t flags, mask, shift;
    bool slotAlways, thinning, sizeVar, gl;
    const float *thin;
    double m[16];
    double corner[12];
    uint32_t normal[3];
};

PF_SSE static inline void loadEm(Em &em, uint8_t *e) {
    em.e = e;
    em.one = D(gf(C_ONE)), em.zero = D(gf(C_ZERO)), em.c255 = D(gf(C_255)), em.c512 = D(gf(C_512));
    em.c099 = D(gf(C_099)), em.c0005 = D(gf(C_0005)), em.tailmin = D(gf(C_TAILMIN));
    em.f1b0 = D(ef(e, 0x1B0)), em.f1b4 = D(ef(e, 0x1B4)), em.f1b8 = D(ef(e, 0x1B8)), em.f1c0 = D(ef(e, 0x1C0));
    em.f264 = D(ef(e, 0x264)), em.alpha = D(ef(e, 0x1A8)), em.us = D(ef(e, 0x10)), em.vs = D(ef(e, 0x14));
    em.usvs = _mm_set_pd(em.vs, em.us);
    em.spin = ef(e, 0x18C), em.tailLen = ef(e, 0xB4);
    em.flags = eu(e, 0x1AC), em.mask = eu(e, 0x19C) - 1, em.shift = eu(e, 0xC) & 31;
    // 0x7B2A5E: the slot is computed unless f1b4 >= 1 and f1c0 == 0
    em.thinning = em.f1b4 < em.one;
    em.sizeVar = !(em.f1c0 == em.zero);
    em.slotAlways = em.thinning || em.sizeVar;
    em.gl = rd<uint32_t>(rd<uintptr_t>(G_GXDEV) + 0x258) == 1;
    em.thin = (const float *)G_THIN;
    for (int i = 0; i < 16; i++) em.m[i] = D(gf(G_VIEW + 4 * i));
    for (int i = 0; i < 12; i++) em.corner[i] = D(gf(G_CORNERS + 4 * i));
    for (int k = 0; k < 4; k++) {
        em.cxy[k] = _mm_cvtps_pd(_mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)(T_CORNER + 8 * k))));
        em.cuv[k] = _mm_cvtps_pd(_mm_castsi128_ps(_mm_loadl_epi64((const __m128i *)(T_UV + 8 * k))));
    }
    memcpy(em.normal, (const void *)G_NORMAL, 12);
}

// The vertex pointers for one emitter, kept in registers.
struct Out {
    uint8_t *p0, *p1, *p2, *p3;
    int32_t s0, s1, s2, s3;
    uint32_t count;
};

PF_SSE static inline void next(Out &o, const Em &em, uint32_t color) {
    memcpy(o.p1, em.normal, 12);
    memcpy(o.p2, &color, 4);
    o.count++;
    o.p0 += o.s0, o.p1 += o.s1, o.p2 += o.s2, o.p3 += o.s3;
}
// (x, y) and (u, v) as packed doubles, rounded to float here.
PF_SSE static inline void vertexP(Out &o, const Em &em, __m128d xy, float z, uint32_t color, __m128d uv) {
    _mm_storel_pi((__m64 *)o.p0, _mm_cvtpd_ps(xy));
    memcpy(o.p0 + 8, &z, 4);
    _mm_storel_pi((__m64 *)o.p3, _mm_cvtpd_ps(uv));
    next(o, em, color);
}
PF_SSE static inline void vertexS(Out &o, const Em &em, float x, float y, float z, uint32_t color, __m128d uv) {
    memcpy(o.p0, &x, 4), memcpy(o.p0 + 4, &y, 4), memcpy(o.p0 + 8, &z, 4);
    _mm_storel_pi((__m64 *)o.p3, _mm_cvtpd_ps(uv));
    next(o, em, color);
}

// The client's "+512.0f, store as float, bits >> 14" rounding, two lanes.
PF_SSE static inline __m128i round512x2(const Em &em, __m128d v) {
    return _mm_srli_epi32(_mm_castps_si128(_mm_cvtpd_ps(_mm_add_pd(v, _mm_set1_pd(em.c512)))), 14);
}
PF_SSE static inline __m128d i32x2(int32_t lo, int32_t hi) { return _mm_cvtepi32_pd(_mm_set_epi32(0, 0, hi, lo)); }

// --- 0x7B9B10: track values --------------------------------------------------------------

PF_SSE static inline void track(const Em &em, uint8_t *tr, float age, uint32_t *color, uint32_t *texA,
                                uint32_t *texB, float *size) {
    if (eu(tr, 0x50) != 0x3F800000u) { // the pow path: the client's own function
        ((TrackFn)ADDR_TRACK)(tr, 0, age, tof(em.alpha), color, texA, texB, size);
        return;
    }
    const double f = D(tof(((D(age) - D(ef(tr, 0x2C))) * D(ef(tr, 0x30))) * em.c099 + em.c0005));
    const __m128d f2 = _mm_set1_pd(f);
    // lanes (c3, c2): c3 is also multiplied by alpha (x * 1.0 is x, NaN included)
    const __m128d a32 = _mm_mul_pd(_mm_add_pd(_mm_mul_pd(i32x2(rd<int32_t>(tr, 4), rd<int32_t>(tr, 8)), f2),
                                              _mm_set_pd((double)tr[2], (double)tr[3])),
                                   _mm_set_pd(1.0, em.alpha));
    const __m128d a10 = _mm_add_pd(_mm_mul_pd(i32x2(rd<int32_t>(tr, 0xC), rd<int32_t>(tr, 0x10)), f2),
                                   _mm_set_pd((double)tr[0], (double)tr[1]));
    const __m128d atx = _mm_add_pd(_mm_mul_pd(i32x2(rd<int32_t>(tr, 0x18), rd<int32_t>(tr, 0x20)), f2),
                                   i32x2(rd<int32_t>(tr, 0x14), rd<int32_t>(tr, 0x1C)));
    const __m128i r32 = round512x2(em, a32), r10 = round512x2(em, a10), rtx = round512x2(em, atx);
    // bytes: c0 | c1 << 8 | c2 << 16 | c3 << 24
    const uint32_t c3 = (uint32_t)_mm_cvtsi128_si32(r32) & 0xFF;
    const uint32_t c2 = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(r32, 4)) & 0xFF;
    const uint32_t c1 = (uint32_t)_mm_cvtsi128_si32(r10) & 0xFF;
    const uint32_t c0 = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(r10, 4)) & 0xFF;
    *color = c0 | (c1 << 8) | (c2 << 16) | (c3 << 24);
    *size = tof(f * D(ef(tr, 0x28)) + D(ef(tr, 0x24)));
    *texA = (uint32_t)_mm_cvtsi128_si32(rtx) & 0xFF;
    *texB = (uint32_t)_mm_cvtsi128_si32(_mm_srli_si128(rtx, 4)) & 0xFF;
}

// --- 0x7B2A50: one particle --------------------------------------------------------------

PF_SSE static inline int quad(const Em &em, uint8_t *p, Out &o) {
    uint32_t slot = 0;
    const float age = ef(p, 0x1C);
    if (em.slotAlways) {
        double t = em.f1b0 * D(age);
        if (t < em.zero) t = em.zero;
        else if (!(t < em.c255)) t = em.c255;
        slot = ((fbits(tof(t + em.c512)) >> 14) + ((uint32_t)(uintptr_t)p >> 5)) & 0x7F;
    }
    const double thin = D(em.thin[slot]);
    if (em.thinning && thin > em.f1b4) return 0;

    uint32_t color = 0, texA, texB;
    float size;
    track(em, em.e + 0xBC + 0x60 * p[0xC], age, &color, &texA, &texB, &size);
    if (em.gl) color = (color & 0xFF00FF00u) | ((color & 0xFF) << 16) | ((color >> 16) & 0xFF);
    if (em.sizeVar) size = tof(((thin * em.f1c0) + em.f1b8) * D(size));
    const uint32_t flags = em.flags;
    if (flags & 0x200) size = tof(D(size) * em.f264);

    // 0x7BCA80: view position (through the function when another DLL replaced it).
    const double *m = em.m;
    float px, py, pz;
    if (g_callXform) {
        float out[3];
        ((XformFn)ADDR_XFORM3)(out, (const float *)p, (const float *)G_VIEW);
        px = out[0], py = out[1], pz = out[2];
    } else {
        const double ppx = D(ef(p, 0)), ppy = D(ef(p, 4)), ppz = D(ef(p, 8));
        px = tof(((m[8] * ppz + m[4] * ppy) + ppx * m[0]) + m[12]);
        py = tof(((m[9] * ppz + m[1] * ppx) + m[5] * ppy) + m[13]);
        pz = tof(((m[10] * ppz + m[2] * ppx) + m[6] * ppy) + m[14]);
    }
    const double s = D(size), dpx = D(px), dpy = D(py), dpz = D(pz);
    const __m128d s2 = _mm_set1_pd(s), pxy = _mm_set_pd(dpy, dpx), usvs = em.usvs;

    if (flags & 4) { // head
        // (u0, v0) = float(col * us), float(row * vs)
        const __m128d uv0 = _mm_cvtps_pd(_mm_cvtpd_ps(
            _mm_mul_pd(_mm_set_pd((double)((int32_t)texA >> em.shift), (double)(texA & em.mask)), usvs)));
        if (D(em.spin) == em.zero) {
            if (flags & 0x2000) {
                const double *cn = em.corner;
                for (int k = 0; k < 4; k++) {
                    const double *c3 = cn + 3 * k;
                    vertexP(o, em, _mm_add_pd(_mm_mul_pd(s2, _mm_loadu_pd(c3)), pxy), tof(D(tof(s * c3[2])) + dpz),
                            color, _mm_add_pd(_mm_mul_pd(em.cuv[k], usvs), uv0));
                }
            } else {
                for (int k = 0; k < 4; k++)
                    vertexP(o, em, _mm_add_pd(_mm_mul_pd(s2, em.cxy[k]), pxy), pz, color,
                            _mm_add_pd(_mm_mul_pd(em.cuv[k], usvs), uv0));
            }
        } else {
            float ang = tof(D(em.spin) * D(age));
            if ((flags & 0x8000) && ((uintptr_t)p & 0x20)) ang = -ang;
            if (flags & 0x2000) {
                float r[16];
                const double *cn = em.corner;
                for (int k = 0; k < 4; k++) {
                    // the client builds the matrix again for every corner
                    ((AxisRotFn)ADDR_AXISROT)(r, (const float *)(em.e + 0x284), ang, 1);
                    const double cx = cn[3 * k], cy = cn[3 * k + 1], cz = cn[3 * k + 2];
                    const double a = (D(r[0]) * cx + D(r[1]) * cy) + D(r[2]) * cz;
                    const double b = (D(r[4]) * cy + D(r[5]) * cz) + D(r[3]) * cx;
                    const float c = tof((D(r[7]) * cy + D(r[8]) * cz) + D(r[6]) * cx);
                    vertexS(o, em, tof(D(tof(a * s)) + dpx), tof(b * s + dpy), tof(D(c) * s + dpz), color,
                            _mm_add_pd(_mm_mul_pd(em.cuv[k], usvs), uv0));
                }
            } else {
                float sn, cs;
                sincosf87(ang, &sn, &cs);
                const double sc = D(tof(D(sn) * s)), cc = D(tof(D(cs) * s));
                for (int k = 0; k < 4; k++) {
                    const double a = _mm_cvtsd_f64(em.cxy[k]), b = _mm_cvtsd_f64(_mm_unpackhi_pd(em.cxy[k], em.cxy[k]));
                    vertexS(o, em, tof((a * cc + dpx) - b * sc), tof((a * sc + b * cc) + dpy), pz, color,
                            _mm_add_pd(_mm_mul_pd(em.cuv[k], usvs), uv0));
                }
            }
        }
    }

    if (flags & 8) { // tail
        const __m128d uvT = _mm_cvtps_pd(_mm_cvtpd_ps(
            _mm_mul_pd(_mm_set_pd((double)((int32_t)texB >> em.shift), (double)(texB & em.mask)), usvs)));
        float len = em.tailLen;
        if ((flags & 0x10000) && D(len) > D(age)) len = age;
        // 0x7BCB40 on (-velocity, 0)
        float o0, o1, o2;
        if (g_callXform) {
            const float v[4] = {-ef(p, 0x10), -ef(p, 0x14), -ef(p, 0x18), 0.0f};
            float out[4];
            ((XformFn)ADDR_XFORM4)(out, v, (const float *)G_VIEW);
            o0 = out[0], o1 = out[1], o2 = out[2];
        } else {
            const double v0 = D(-ef(p, 0x10)), v1 = D(-ef(p, 0x14)), v2 = D(-ef(p, 0x18)), v3 = 0.0;
            o0 = tof(((m[12] * v3 + m[8] * v2) + m[4] * v1) + v0 * m[0]);
            o1 = tof(((m[13] * v3 + m[1] * v0) + m[9] * v2) + m[5] * v1);
            o2 = tof(((m[14] * v3 + m[2] * v0) + m[10] * v2) + m[6] * v1);
        }
        const float dx = tof(D(len) * D(o0)), dy = tof(D(len) * D(o1)), dz = tof(D(len) * D(o2));
        const double q = D(dy) * D(dy) + D(dx) * D(dx);
        if (lessOrUnord(q, em.tailmin)) {
            for (int k = 0; k < 4; k++)
                vertexP(o, em, _mm_add_pd(_mm_mul_pd(s2, em.cxy[k]), pxy), pz, color,
                        _mm_add_pd(_mm_mul_pd(em.cuv[k], usvs), uvT));
            return 1;
        }
        const double A = D(dx) + dpx, B = D(dy) + dpy;
        const float zt = tof(D(dz) + dpz);
        const double r = s / _mm_cvtsd_f64(_mm_sqrt_sd(_mm_setzero_pd(), _mm_set_sd(D(tof(q)))));
        const double ex = D(tof(D(dx) * r));
        const double ey = r * D(dy);
        vertexS(o, em, tof(dpx - ey), tof(ex + dpy), pz, color, _mm_add_pd(_mm_mul_pd(em.cuv[0], usvs), uvT));
        vertexS(o, em, tof(dpx + ey), tof(dpy - ex), pz, color, _mm_add_pd(_mm_mul_pd(em.cuv[1], usvs), uvT));
        vertexS(o, em, tof(A - ey), tof(B + ex), zt, color, _mm_add_pd(_mm_mul_pd(em.cuv[2], usvs), uvT));
        vertexS(o, em, tof(A + ey), tof(B - ex), zt, color, _mm_add_pd(_mm_mul_pd(em.cuv[3], usvs), uvT));
    }
    return 1;
}

// --- 0x7B3A10: one emitter ---------------------------------------------------------------

struct Key {
    float depth;
    uint8_t *p;
};

// The client's heap on a local array (1-based, slot 0 unused): the exact pop
// order, ties and NaN included. in[0..n-1] pushed in that order, out[0..n-1]
// = the popped order; h needs n + 1 entries.
PF_SSE static inline void heapOrder(const Key *in, uint32_t n, Key *h, Key *out) {
    uint32_t count = 1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t c = count++;
        while (c > 1) {
            uint32_t par = c >> 1;
            if (lessOrUnord(D(in[i].depth), D(h[par].depth))) break;
            h[c] = h[par];
            c = par;
        }
        h[c] = in[i];
    }
    for (uint32_t k = 0; k < n; k++) {
        Key top = h[1];
        Key last = h[count - 1];
        count--;
        if (count >= 2) {
            uint32_t nn = count - 1, half = nn >> 1, i = 1;
            while (i <= half) {
                uint32_t c = 2 * i;
                if (c < nn && !lessOrUnord(D(h[c + 1].depth), D(h[c].depth))) c++;
                if (!lessOrUnord(D(last.depth), D(h[c].depth))) break;
                h[i] = h[c];
                i = c;
            }
            h[i] = last;
        }
        out[k] = top;
    }
}

constexpr uint32_t MAX_SORT = 4096;
constexpr uint32_t RANK_MAX = 64; // rank sort up to this many keys, radix sort above

// Scratch: keys in push order, the sorted / popped order, radix temp, the
// heap (n + 1), keys as a float array for the rank sort (padded to 4).
struct Scratch {
    Key keys[MAX_SORT];
    Key order[MAX_SORT];
    Key tmp[MAX_SORT];
    Key heap[MAX_SORT + 1];
    alignas(16) float kf[RANK_MAX + 4];
    uint32_t hist[4][256];
};

// Decreasing order of distinct, non-NaN keys, without data-dependent
// branches (random depths make a comparison sort mispredict half its
// branches). Returns false when two keys are equal (then the caller uses the
// heap): ranks are only a permutation for distinct keys.
PF_SSE static inline bool rankSort(Scratch &sc, uint32_t n) {
    const uint32_t n4 = (n + 3) & ~3u;
    for (uint32_t i = 0; i < n; i++) sc.kf[i] = sc.keys[i].depth;
    for (uint32_t i = n; i < n4; i++) sc.kf[i] = __builtin_nanf(""); // compares false both ways
    bool tie = false;
    for (uint32_t i = 0; i < n; i++) {
        const __m128 ki = _mm_set1_ps(sc.kf[i]);
        __m128i gt = _mm_setzero_si128(), eq = _mm_setzero_si128();
        for (uint32_t j = 0; j < n4; j += 4) {
            const __m128 v = _mm_load_ps(sc.kf + j);
            gt = _mm_sub_epi32(gt, _mm_castps_si128(_mm_cmpgt_ps(v, ki)));
            eq = _mm_sub_epi32(eq, _mm_castps_si128(_mm_cmpeq_ps(v, ki)));
        }
        gt = _mm_add_epi32(gt, _mm_srli_si128(gt, 8)), gt = _mm_add_epi32(gt, _mm_srli_si128(gt, 4));
        eq = _mm_add_epi32(eq, _mm_srli_si128(eq, 8)), eq = _mm_add_epi32(eq, _mm_srli_si128(eq, 4));
        tie |= _mm_cvtsi128_si32(eq) != 1;
        sc.order[(uint32_t)_mm_cvtsi128_si32(gt) & (MAX_SORT - 1)] = sc.keys[i];
    }
    return !tie;
}

// LSD radix sort, 4 x 8 bits, on keys mapped so that unsigned decreasing =
// float decreasing (+0 and -0 differ here; the tie check after it treats them
// as equal, as the heap does).
PF_SSE static inline void radixSort(Scratch &sc, uint32_t n) {
    memset(sc.hist, 0, sizeof sc.hist);
    auto key = [](float f) {
        uint32_t b = fbits(f);
        return ~(b ^ ((b >> 31) ? 0xFFFFFFFFu : 0x80000000u)); // ascending of the result = decreasing float
    };
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = key(sc.keys[i].depth);
        sc.hist[0][k & 0xFF]++, sc.hist[1][(k >> 8) & 0xFF]++, sc.hist[2][(k >> 16) & 0xFF]++, sc.hist[3][k >> 24]++;
    }
    for (int d = 0; d < 4; d++) {
        uint32_t sum = 0;
        for (int b = 0; b < 256; b++) {
            uint32_t c = sc.hist[d][b];
            sc.hist[d][b] = sum, sum += c;
        }
    }
    const Key *src = sc.keys;
    Key *dst = sc.tmp;
    for (int d = 0; d < 4; d++) {
        for (uint32_t i = 0; i < n; i++) {
            uint32_t k = key(src[i].depth);
            dst[sc.hist[d][(k >> (8 * d)) & 0xFF]++] = src[i];
        }
        src = dst;
        dst = (dst == sc.tmp) ? sc.order : sc.tmp;
    }
    // four passes: tmp, order, tmp, order -> the result is in sc.order
}

struct Stats {
    uint32_t calls, fallback, heapRuns, particles;
};

// The client code and data the port mirrors: FNV-1a over these ranges must be
// k_fingerprint (tests/test_particlefill.cpp checks it against WoW.exe), or
// another DLL / a patched client changed something and the DLL does not
// install the target.
struct Range {
    uint32_t addr, size;
};
const Range k_ranges[] = {
    {0x7B2A50, 0x7B34D1 - 0x7B2A50}, // 0x7B2A50 quad builder
    {0x7B3A10, 0x7B3C4D - 0x7B3A10}, // 0x7B3A10 the target
    {0x7B63A0, 0x7B643D - 0x7B63A0}, // heap grow (its count convention)
    {0x7B64A0, 0x7B64F1 - 0x7B64A0}, // heap erase
    {0x7B9B10, 0x7B9C62 - 0x7B9B10}, // track values
    {0x58A230, 0x58A23B - 0x58A230}, // Gx device api getter
    {0x5923D0, 0x5923D7 - 0x5923D0},
    {0x7FF9D8, 4}, {0x7FFD74, 4}, {0x7FFE58, 4}, {0x8029CC, 4}, {0x80C744, 4}, {0x808AAC, 4}, {0x807A3C, 4},
    {0x87D714, 0x40}, // corner and texcoord tables
};
inline uint32_t fnv(uint32_t h, const Range &r) {
    for (uint32_t i = 0; i < r.size; i++) h = (h ^ ((const uint8_t *)(uintptr_t)r.addr)[i]) * 16777619u;
    return h;
}
inline uint32_t fingerprint() {
    uint32_t h = 2166136261u;
    for (const Range &r : k_ranges) h = fnv(h, r);
    return h;
}
constexpr uint32_t k_fingerprint = 0xA9908E32; // WoW.exe 1.12.1 (5875) of D:/OctoWoW, 30 Nov 2026

// The two transforms: the client's bytes (inlined by the port), or a jmp at
// the entry (another DLL's replacement: the port calls them), else refused.
const Range k_xform[2] = {{ADDR_XFORM3, 0x7BCADD - 0x7BCA80}, {ADDR_XFORM4, 0x7BCBCC - 0x7BCB40}};
constexpr uint32_t k_xformHash[2] = {0xFBAC80E4, 0x84243F98};
enum XformState { XFORM_CLIENT, XFORM_HOOKED, XFORM_OTHER };
inline XformState xformState() {
    bool hooked = false;
    for (int i = 0; i < 2; i++) {
        if (fnv(2166136261u, k_xform[i]) == k_xformHash[i]) continue;
        if (*(const uint8_t *)(uintptr_t)k_xform[i].addr != 0xE9) return XFORM_OTHER;
        hooked = true;
    }
    return hooked ? XFORM_HOOKED : XFORM_CLIENT;
}

PF_SSE static inline void fill(uint8_t *e, VertCtx *ctx, FillFn orig, Scratch &sc, Stats &stats) {
    stats.calls++;
    const uint32_t flags = eu(e, 0x1AC);
    const uint32_t pops = rd<uint32_t>(G_POPS);
    const uint32_t n = eu(e, 0x64);
    if ((flags & 0x10) && (rd<uint32_t>(G_HEAPCOUNT) != 1 || pops != n || n > MAX_SORT)) {
        stats.fallback++;
        orig(e, 0, ctx);
        return;
    }
    uint8_t *base = eu(e, 0x28) ? (uint8_t *)(uintptr_t)eu(e, 0x4C) : (uint8_t *)(uintptr_t)eu(e, 0x3C);
    const uint32_t shiftP = eu(e, 0x28) ? 6 : 5;
    const uint32_t *idx = (const uint32_t *)(uintptr_t)eu(e, 0x5C);
    Em em;
    loadEm(em, e);
    Out o = {ctx->ptr[0], ctx->ptr[1], ctx->ptr[2],   ctx->ptr[3],   ctx->stride[0],
             ctx->stride[1], ctx->stride[2], ctx->stride[3], ctx->count};
    if (flags & 0x10) {
        // the view depth of 0x7B3A40, in push (array) order
        const double mx = em.m[2], my = em.m[6], mz = em.m[10], mw = em.m[14];
        bool ok = true;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t *p = base + (idx[i] << shiftP);
            const float d = tof(((mz * D(ef(p, 8)) + my * D(ef(p, 4))) + mx * D(ef(p, 0))) + mw);
            ok &= d == d;
            sc.keys[i] = {d, p};
        }
        if (ok && n > 1) {
            if (n <= RANK_MAX) {
                ok = rankSort(sc, n);
            } else {
                radixSort(sc, n);
                for (uint32_t i = 1; i < n && ok; i++) ok = sc.order[i - 1].depth > sc.order[i].depth;
            }
        } else if (ok && n == 1) {
            sc.order[0] = sc.keys[0];
        }
        if (!ok) { // equal depths or NaN: the client's heap, step by step
            heapOrder(sc.keys, n, sc.heap, sc.order);
            stats.heapRuns++;
        }
        for (uint32_t i = 0; i < n; i++) quad(em, sc.order[i].p, o);
    } else {
        for (uint32_t i = 0; i < pops; i++) quad(em, base + (idx[i] << shiftP), o);
    }
    stats.particles += (flags & 0x10) ? n : pops;
    ctx->ptr[0] = o.p0, ctx->ptr[1] = o.p1, ctx->ptr[2] = o.p2, ctx->ptr[3] = o.p3;
    ctx->count = o.count;
    uint32_t q = o.count / eu(e, 0x9C); // unsigned, as the client (a zero vpp faults there too)
    memcpy(e + 0x1C, &q, 4);
}

} // namespace pfill
