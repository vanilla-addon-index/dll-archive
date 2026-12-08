// M2 animation LOD (0.9.65, setting m2animlod, default off): the rules, shared by
// the DLL (perf_m2animlod.cpp) and the test (tests/test_m2animlod.cpp).
// Why and how: docs/m2-animlod.md.
//
// The world's M2 scene animates every queued model every frame: 0x707680 calls
// CM2Model 0x714260 for each root model (attached models are animated from their
// parent). 0x714260 evaluates the bone tracks at the scene time and builds the
// bone matrices IN VIEW SPACE:
//   +0xFC  = +0xBC (world matrix, set by the owner) x the parent matrix (the scene's
//            view for a root, the parent's bone x attachment offset for a child)
//   +0x84  = squared length of +0xFC's translation (distance to the camera squared)
//            (a child whose parent has no flag 1 at +4 copies its parent's)
//   [+0x94] = one 4x4 matrix per bone (header +0x34 bones), root bones built on +0xFC
// Animation time is absolute (scene time minus the sequence start), so a model whose
// 0x714260 is skipped for k frames resumes at the right pose: nothing to accumulate.
//
// A skipped model keeps its last pose but must stay correct in view space, since the
// camera and the model move every frame: every view-space matrix of the model and of
// the attached models its 0x714260 would have animated is multiplied by
//   C = inverse(old +0xFC) x new +0xFC
// (the same rigid change for the whole tree: a child's parent matrix is the parent's
// bone, which also gets x C). Readers then get valid matrices: the draw, the client's
// bone / attachment queries (0x711DD0, 0x711E60, 0x712D50 ...: they call the
// animate-if-needed 0x714000, which sees this frame's stamp and returns, then read
// the bones x the scene's inverse view), particles and ribbons (0x718960 still runs
// every frame on the corrected bones).
//
// What is NOT exact on a skipped frame: the pose is 1-3 frames old (or up to
// offscreen_every frames off screen), and billboarded bones keep last frame's
// facing relative to the model instead of turning to the camera.
#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

namespace m2lod {

// Row-vector 4x4 matrices (D3D layout, as the client stores them).
struct Mat {
    float m[16];
};

inline void mul(const float *a, const float *b, float *out) { // out = a x b (out may not alias)
    for (int r = 0; r < 4; r++) {
        const float a0 = a[r * 4], a1 = a[r * 4 + 1], a2 = a[r * 4 + 2], a3 = a[r * 4 + 3];
        for (int c = 0; c < 4; c++)
            out[r * 4 + c] = a0 * b[c] + a1 * b[4 + c] + a2 * b[8 + c] + a3 * b[12 + c];
    }
}

// Inverse of an affine matrix (last column 0, 0, 0, 1). False when it is not affine
// or (nearly) singular: the caller then animates normally.
inline bool affineInverse(const float *m, float *out) {
    if (fabsf(m[3]) > 1e-4f || fabsf(m[7]) > 1e-4f || fabsf(m[11]) > 1e-4f || fabsf(m[15] - 1.0f) > 1e-4f)
        return false;
    const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
    const float A = e * i - f * h, B = -(d * i - f * g), Cc = d * h - e * g;
    const float det = a * A + b * B + c * Cc;
    if (!(fabsf(det) > 1e-12f) || !isfinite(det)) return false;
    const float s = 1.0f / det;
    out[0] = A * s;
    out[1] = -(b * i - c * h) * s;
    out[2] = (b * f - c * e) * s;
    out[4] = B * s;
    out[5] = (a * i - c * g) * s;
    out[6] = -(a * f - c * d) * s;
    out[8] = Cc * s;
    out[9] = -(a * h - b * g) * s;
    out[10] = (a * e - b * d) * s;
    out[3] = out[7] = out[11] = 0.0f;
    const float tx = m[12], ty = m[13], tz = m[14];
    out[12] = -(tx * out[0] + ty * out[4] + tz * out[8]);
    out[13] = -(tx * out[1] + ty * out[5] + tz * out[9]);
    out[14] = -(tx * out[2] + ty * out[6] + tz * out[10]);
    out[15] = 1.0f;
    return true;
}

// C = inverse(oldFc) x newFc. False: not invertible.
inline bool correction(const float *oldFc, const float *newFc, float *c) {
    float inv[16];
    if (!affineInverse(oldFc, inv)) return false;
    mul(inv, newFc, c);
    for (int k = 0; k < 16; k++)
        if (!isfinite(c[k])) return false;
    return true;
}

// m = m x c, in place.
inline void applyInPlace(float *m, const float *c) {
    float t[16];
    mul(m, c, t);
    memcpy(m, t, sizeof t);
}

// Largest scale of a matrix's 3x3 part (row lengths).
inline float maxScale(const float *m) {
    float s = 0;
    for (int r = 0; r < 3; r++) {
        float l = m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] + m[r * 4 + 2] * m[r * 4 + 2];
        if (l > s) s = l;
    }
    return sqrtf(s);
}

// --- Frustum -----------------------------------------------------------------------------

// Projection scales (P00, P11) from the projection matrix; valid only for a sane
// perspective projection (else the off-screen skip stays off).
struct Proj {
    float sx = 0, sy = 0;
    bool valid = false;
};

inline Proj projFrom(const float *p) {
    Proj r;
    r.sx = p[0];
    r.sy = p[5];
    r.valid = isfinite(r.sx) && isfinite(r.sy) && r.sx > 0.05f && r.sx < 20.0f && r.sy > 0.05f && r.sy < 20.0f &&
              fabsf(p[11] - 1.0f) < 1e-3f && fabsf(p[15]) < 1e-3f;
    return r;
}

// A sphere (view-space centre x, y, z, radius r) touches the view (left-handed view
// space, +z forward; side planes of the projection, no near / far test beyond
// "not wholly behind the camera").
inline bool sphereInView(float x, float y, float z, float r, const Proj &p) {
    if (z < -r) return false;
    if (p.sx * fabsf(x) - z > r * sqrtf(p.sx * p.sx + 1.0f)) return false;
    if (p.sy * fabsf(y) - z > r * sqrtf(p.sy * p.sy + 1.0f)) return false;
    return true;
}

// --- Schedule ----------------------------------------------------------------------------

struct Params {
    bool lod = true;        // m2animlod_lod: distance tiers
    bool offscreen = true;  // m2animlod_offscreen: models outside the view
    float near2 = 0, far2 = 0; // squared tier distances (yards^2): beyond near every2nd, beyond far every4th
    int nearEvery = 2, farEvery = 4;
    int offscreenEvery = 8; // off screen: still animated one frame out of this many (pose refresh)
    float minRadius = 3.0f; // yards, at least this radius for the view test
    float radiusScale = 1.5f; // bounding radius x this (limbs, wings, weapons beyond the bounds)
};

enum Action {
    ANIMATE,      // the client's 0x714260
    SKIP_LOD,     // far: last pose, view-space corrected
    SKIP_OFFSCREEN, // outside the view: last pose, view-space corrected
};

// Stable per-model phase so skipped frames are spread over the models.
inline uint32_t phaseOf(uint32_t model) { return (model >> 4) * 2654435761u >> 16; }

inline bool due(uint32_t frame, uint32_t phase, int every) {
    return every <= 1 || (frame + phase) % (uint32_t)every == 0;
}

// dist2: squared distance to the camera (yards^2); inView from sphereInView (true when
// unknown). Callers have already handled protected models and models whose matrices are
// not from last frame (those always animate).
inline Action decide(const Params &p, uint32_t frame, uint32_t phase, float dist2, bool inView) {
    if (p.offscreen && !inView) return due(frame, phase, p.offscreenEvery) ? ANIMATE : SKIP_OFFSCREEN;
    if (!p.lod) return ANIMATE;
    int every = 1;
    if (p.far2 > 0 && dist2 >= p.far2) every = p.farEvery;
    else if (p.near2 > 0 && dist2 >= p.near2) every = p.nearEvery;
    return due(frame, phase, every) ? ANIMATE : SKIP_LOD;
}

} // namespace m2lod
