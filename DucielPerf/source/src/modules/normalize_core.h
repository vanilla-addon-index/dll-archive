// Shadow call demo target (docs/shadowcall.md): the client's 3D vector
// normalize, 0x6720F0, against SSE2 replacements. Shared by the DLL
// (shadow_normalize.cpp) and tests/test_shadowcall.cpp.
//
//   0x6720F0  C3Vector::Normalize  __thiscall(float v[3]), 59 bytes, 9 callers, x87:
//               len = sqrt(x*x + y*y + z*z)    (on the x87 stack, never stored)
//               inv = 1.0f / len               (fdivr dword [0x7FF9D8] = 1.0f)
//               v[i] = (float)(inv * v[i])     (fmul dword, fstp dword)
//             A zero vector gives NaNs (0 * inf), as in the client.
//
// Every operation is rounded to the precision of the x87 control word; only
// the three stores round to float. Under the client's control word (53-bit
// precision, docs/shadowcall.md) that is exactly double arithmetic, so
// normalizeDouble is bit-exact; normalizeFloat (every step in float) differs
// by an ulp now and then. Under a 24-bit control word it is the other way round.
#pragma once

#include <emmintrin.h>
#include <stdint.h>

#include "../core/shadowcall_core.h"

namespace normalize {

constexpr uintptr_t ADDR = 0x6720F0;
constexpr uint32_t CONST_ONE_OFFSET = 0x22; // imm32 of fdivr dword [0x7FF9D8]
const uint8_t k_bytes[59] = {
    0xD9, 0x41, 0x08, 0xD9, 0x41, 0x04, 0xD9, 0x01, 0xD9, 0xC0, 0xD8, 0xC9, 0xD9, 0xC2, 0xD8, 0xCB, 0xDE,
    0xC1, 0xD9, 0xC3, 0xD8, 0xCC, 0xDE, 0xC1, 0xD9, 0xFA, 0xDD, 0xDB, 0xDD, 0xD8, 0xDD, 0xD8, 0xD8, 0x3D,
    0xD8, 0xF9, 0x7F, 0x00, 0xD9, 0xC0, 0xD8, 0x09, 0xD9, 0x19, 0xD9, 0xC0, 0xD8, 0x49, 0x04, 0xD9, 0x59,
    0x04, 0xD8, 0x49, 0x08, 0xD9, 0x59, 0x08, 0xC3};

// __thiscall(v) as __fastcall(v, edx): no stack arguments, edx unused.
typedef void(__fastcall *Fn)(float *v, uint32_t edx);

// The same operations in double (SSE2 scalar), stored as float: the x87 code
// under a 53-bit control word. x*x of two floats is exact in double.
__attribute__((target("sse2"))) inline void normalizeDouble(float *v) {
    __m128d x = _mm_cvtss_sd(_mm_setzero_pd(), _mm_load_ss(v));
    __m128d y = _mm_cvtss_sd(_mm_setzero_pd(), _mm_load_ss(v + 1));
    __m128d z = _mm_cvtss_sd(_mm_setzero_pd(), _mm_load_ss(v + 2));
    __m128d s = _mm_add_sd(_mm_add_sd(_mm_mul_sd(x, x), _mm_mul_sd(y, y)), _mm_mul_sd(z, z));
    __m128d inv = _mm_div_sd(_mm_set_sd(1.0), _mm_sqrt_sd(s, s));
    _mm_store_ss(v, _mm_cvtsd_ss(_mm_setzero_ps(), _mm_mul_sd(inv, x)));
    _mm_store_ss(v + 1, _mm_cvtsd_ss(_mm_setzero_ps(), _mm_mul_sd(inv, y)));
    _mm_store_ss(v + 2, _mm_cvtsd_ss(_mm_setzero_ps(), _mm_mul_sd(inv, z)));
}

// Every step in float (what a straight C port compiles to): the x87 code
// under a 24-bit control word, except where a square overflows float range.
__attribute__((target("sse2"))) inline void normalizeFloat(float *v) {
    __m128 x = _mm_load_ss(v), y = _mm_load_ss(v + 1), z = _mm_load_ss(v + 2);
    __m128 s = _mm_add_ss(_mm_add_ss(_mm_mul_ss(x, x), _mm_mul_ss(y, y)), _mm_mul_ss(z, z));
    __m128 inv = _mm_div_ss(_mm_set_ss(1.0f), _mm_sqrt_ss(s));
    _mm_store_ss(v, _mm_mul_ss(inv, x));
    _mm_store_ss(v + 1, _mm_mul_ss(inv, y));
    _mm_store_ss(v + 2, _mm_mul_ss(inv, z));
}

inline void __fastcall replDouble(float *v, uint32_t) { normalizeDouble(v); }
inline void __fastcall replFloat(float *v, uint32_t) { normalizeFloat(v); }

// What the function touches: the vector, read and written in place.
const shadow::Field k_fields[] = {shadow::f32("v", 0, 3)};
inline void declare(shadow::Regions &r, float *v, uint32_t) { r.add("vec", v, 12, k_fields); }

} // namespace normalize
