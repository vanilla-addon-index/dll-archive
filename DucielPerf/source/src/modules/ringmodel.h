// Builds flat ground-ring files in memory (no game calls, host-testable):
//   ringModel(radius, color) -> a flat ring M2 (version 256, WoW 1.12) of that
//                               radius in yards, centred on the model's origin
//   ringTexture()            -> its white radial-gradient BLP2 (palettized, 8-bit alpha)
// The colour comes from the model's static colour track, so one texture serves all.
#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <utility>
#include <vector>

#include "m2patch_core.h"

namespace ringmodel {

constexpr const char *TEXTURE_PATH = "Spells\\DPRing.blp";
constexpr int SEGMENTS = 128;   // around the ring
constexpr float BAND = 0.7f;    // ring width in yards (inward from the radius)
constexpr float LIFT = 0.15f;   // above the origin, against z-fighting with the ground

struct Rgba {
    float r, g, b, a; // 0..1
};

class Buf {
  public:
    std::vector<uint8_t> d;
    uint32_t size() const { return (uint32_t)d.size(); }
    uint32_t reserve(uint32_t n) {
        uint32_t o = size();
        d.resize(o + n, 0);
        return o;
    }
    template <typename T> void put(uint32_t at, T v) { memcpy(&d[at], &v, sizeof v); }
    template <typename T> uint32_t add(T v) {
        uint32_t o = reserve(sizeof v);
        put(o, v);
        return o;
    }
    void align(uint32_t a) {
        while (d.size() % a) d.push_back(0);
    }
    void arr(uint32_t hdr, uint32_t count, uint32_t ofs) {
        put<uint32_t>(hdr, count);
        put<uint32_t>(hdr + 4, ofs);
    }
};

// M2Track (pre-WotLK, 28 bytes) with one key at t=0: no ranges, 1 timestamp, 1 value.
template <typename T> inline void staticTrack(Buf &b, uint32_t track, T value) {
    b.put<uint16_t>(track, 0);          // interpolation: none
    b.put<int16_t>(track + 2, -1);      // global sequence: none
    b.align(4);
    uint32_t ts = b.add<uint32_t>(0);
    uint32_t val = b.add(value);
    b.arr(track + 12, 1, ts);
    b.arr(track + 20, 1, val);
}

struct Vec {
    float x, y, z;
};

// A band drawn as a quad strip: pairs of (outer, inner) points; the texture's u
// runs from the inner edge (0) to the outer edge (1).
struct Pt {
    float x, y;
};
struct Strip {
    std::vector<Pt> outer, inner;
};

inline void addArc(std::vector<Strip> &out, float radius, float from, float to, int segments) {
    Strip s;
    const float ri = radius > BAND ? radius - BAND : 0.0f;
    for (int i = 0; i <= segments; i++) {
        float a = from + (to - from) * (float)i / (float)segments;
        float c = cosf(a), sn = sinf(a);
        s.outer.push_back({c * radius, sn * radius});
        s.inner.push_back({c * ri, sn * ri});
    }
    out.push_back(s);
}

inline std::vector<uint8_t> shapeModel(const std::vector<Strip> &strips, Rgba col);

inline std::vector<uint8_t> ringModel(float radius, Rgba col) {
    std::vector<Strip> s;
    addArc(s, radius, 0.0f, 6.28318530718f, SEGMENTS);
    return shapeModel(s, col);
}

// "D" ring for facing-dependent ranges: radius `front` over the half in front of
// the model (+x, the facing direction), `back` over the half behind, joined by two
// straight bars along the y axis. back < 0.05: no back arc, a half disc outline.
inline std::vector<uint8_t> dRingModel(float front, float back, Rgba col) {
    const float PI = 3.14159265359f;
    if (back > front) back = front;
    std::vector<Strip> s;
    addArc(s, front, -PI / 2, PI / 2, SEGMENTS / 2);
    if (back >= 0.05f) addArc(s, back, PI / 2, 3 * PI / 2, SEGMENTS / 2);
    if (front - back > 0.01f) {
        for (float side : {1.0f, -1.0f}) {
            Strip bar; // outer edge on the y axis, band toward the front
            bar.outer = {{0, side * back}, {0, side * front}};
            float top = sqrtf(fmaxf(front * front - BAND * BAND, back * back)); // stays inside the front arc
            bar.inner = {{BAND, side * back}, {BAND, side * top}};
            s.push_back(bar);
        }
    }
    return shapeModel(s, col);
}

// A triangle mesh: vertex position (yards, model space), texture u/v.
struct MV {
    float x, y, z, u, v;
};
// 1.2 (an icon in a ground shape): its vertices are in the shape's mesh, told apart by their
// v (the alpha ramp is the same all along v, so it is free); u is their alpha, as the others'.
constexpr float ICON_V = -1.0f;
inline bool iconVertex(const MV &v) { return v.v < -0.5f; }
struct Mesh {
    std::vector<MV> v;
    std::vector<uint16_t> t;
    bool full = false; // something did not fit in the 16-bit indices and was left out
    // 1.1 (merge): t[0, fillEnd) are the fill's triangles, the edge bands after them. Not
    // in the file: only shapemerge_core.h reads it.
    uint32_t fillEnd = 0;
    uint32_t fillVerts = 0; // v[0, fillVerts) are the fill's vertices (not shared with the edges)
    float lift = 0.2f; // 1.1: draped: the vertices' height above their ground (DRAPE_LIFT, spec.lift)
    // 1.2: where the icon's texture lies: s = is[0] x + is[1] y + is[2], t the same with it.
    // From the position, so the vertices a cut adds need nothing of their own.
    float is[3] = {0, 0, 0}, it[3] = {0, 0, 0};
};

// 1.2 (worldicon_core.h): a mesh that turns to the camera around (0, 0, pivot), moved up and
// down by `bob` yards every periodMs. Its mesh stands across the x axis, as the client's
// billboards do.
struct Billboard {
    float pivot = 0, half = 0.5f; // half: half the side of the square
    float bob = 0;
    uint32_t periodMs = 2000;
    int keys = 33;
};
// 1.2: the icon of a ground shape: a second submesh (iconVertex) and batch in the same file,
// with two textures multiplied: the alpha ramp (first coordinates) x the icon (second).
// As the game's own two-texture batches (Lacerate_Cast_Base_Q.m2: blend 2, coordinates 0, 1).
struct IconLayer {
    const char *texture;
    Vec tint;      // multiplies the icon's colours
    bool additive; // else alpha blended
};
inline std::vector<uint8_t> meshModel(const Mesh &mesh, Rgba col, const char *texture, const Billboard *bb = nullptr,
                                      const IconLayer *icon = nullptr);

// 1.1: can the game draw a model file of this mesh? Its view needs triangles: WoW
// allocates the per-batch array [CM2Shared + 0x150] only for a view with triangles
// (0x71D88D), and the scene's draw list reads it for every batch (0x707CDC): a view with a
// batch and no triangle is a null read there (the 11 Dec 2026 crash, a merged ring all
// inside its group). The submesh's vertex and index counts are 16-bit, the indices too.
inline bool fileSafe(const Mesh &m) {
    const size_t nv = m.v.size(), nt = m.t.size();
    if (nv == 0 || nv > 65535 || nt < 3 || nt > 65535 || nt % 3 || m.fillEnd > nt || m.fillVerts > nv)
        return false;
    for (uint16_t i : m.t)
        if (i >= nv) return false;
    return true;
}

// Ring strips: per point the inner then the outer vertex (u 0 -> 1, v along the strip).
inline std::vector<uint8_t> shapeModel(const std::vector<Strip> &strips, Rgba col) {
    Mesh m;
    for (const Strip &s : strips) {
        uint32_t first = (uint32_t)m.v.size(), n = (uint32_t)s.outer.size();
        for (uint32_t i = 0; i < n; i++) {
            float v = (float)i / (float)(n - 1);
            m.v.push_back({s.inner[i].x, s.inner[i].y, LIFT, 0.0f, v});
            m.v.push_back({s.outer[i].x, s.outer[i].y, LIFT, 1.0f, v});
        }
        for (uint32_t i = 0; i + 1 < n; i++) {
            uint16_t a0 = (uint16_t)(first + 2 * i), a1 = (uint16_t)(a0 + 1);
            uint16_t c0 = (uint16_t)(a0 + 2), c1 = (uint16_t)(a0 + 3);
            for (uint16_t k : {a0, a1, c1, a0, c1, c0}) m.t.push_back(k);
        }
    }
    return meshModel(m, col, TEXTURE_PATH);
}

// 1.2: the mesh's vertices and triangles with the icon's after the others (a merge cut mixes
// them). *v, *t: where the icon's start. A shape with nothing but its icon gets one triangle of
// no area, so that each of the two submeshes has some (fileSafe).
inline Mesh iconLast(const Mesh &m, uint32_t *v, uint32_t *t) {
    Mesh r;
    r.v.reserve(m.v.size() + 1), r.t.reserve(m.t.size() + 3);
    std::vector<uint16_t> at(m.v.size());
    for (int icon = 0; icon < 2; icon++) {
        if (icon) {
            if (r.t.empty()) r.v.push_back(MV{}), r.t.assign(3, (uint16_t)(r.v.size() - 1));
            *v = (uint32_t)r.v.size(), *t = (uint32_t)r.t.size();
        }
        for (size_t i = 0; i < m.v.size(); i++)
            if (iconVertex(m.v[i]) == (icon != 0)) at[i] = (uint16_t)r.v.size(), r.v.push_back(m.v[i]);
        for (size_t i = 0; i + 2 < m.t.size(); i += 3)
            if (iconVertex(m.v[m.t[i]]) == (icon != 0))
                for (int k = 0; k < 3; k++) r.t.push_back(at[m.t[i + k]]);
    }
    return r;
}

inline std::vector<uint8_t> meshModel(const Mesh &given, Rgba col, const char *texture, const Billboard *bb,
                                      const IconLayer *icon) {
    uint32_t iconV = 0, iconT = 0;
    Mesh sorted;
    if (icon) {
        sorted = iconLast(given, &iconV, &iconT);
        // Nothing of the icon left (all cut), or no index left for the vertex iconLast adds: the shape alone.
        if (iconT == sorted.t.size() || sorted.v.size() > 65535) return meshModel(given, col, texture, bb);
    }
    const Mesh &mesh = icon ? sorted : given;
    float r = 0.5f, zmin = -1.0f, zmax = 1.0f;
    for (const MV &p : mesh.v) {
        r = fmaxf(r, sqrtf(p.x * p.x + p.y * p.y));
        zmin = fminf(zmin, p.z);
        zmax = fmaxf(zmax, p.z);
    }
    if (bb) { // whatever way it is turned, at the top and the bottom of its movement
        r = fmaxf(0.5f, bb->half * 1.4143f);
        zmin = bb->pivot - r;
        zmax = bb->pivot + r + bb->bob;
    }
    // 1.1: never a view without triangles (fileSafe): an empty mesh gets one triangle of
    // no area (nothing drawn). The meshes of shapes without merge always have triangles.
    if (mesh.t.empty() || mesh.v.empty()) {
        Mesh one;
        one.v = mesh.v;
        if (one.v.empty()) one.v.push_back(MV{});
        one.t.assign(3, 0);
        return meshModel(one, col, texture, bb);
    }
    const int nv = (int)mesh.v.size(), nt = (int)mesh.t.size();

    Buf b;
    b.reserve(0x144); // header

    b.put<uint32_t>(0x00, 0x3032444D); // "MD20"
    b.put<uint32_t>(0x04, 0x100);
    const char name[] = "DPRing";
    uint32_t o = b.reserve(sizeof name);
    memcpy(&b.d[o], name, sizeof name);
    b.arr(0x08, sizeof name, o);
    // 0x10 global flags 0, 0x14 global sequences 0

    const float bmin[3] = {-r, -r, zmin}, bmax[3] = {r, r, zmax};
    const float zext = fmaxf(-zmin, zmax);
    const float brad = sqrtf(2.0f * r * r + zext * zext);

    // Animations: one Stand (68 bytes).
    b.align(4);
    o = b.reserve(68);
    b.put<uint16_t>(o + 0, 0);       // Stand
    b.put<uint32_t>(o + 4, 0);       // start
    b.put<uint32_t>(o + 8, 1000);    // end
    b.put<uint32_t>(o + 16, 0x20);   // flags
    b.put<int16_t>(o + 20, 0x7FFF);  // frequency
    for (int i = 0; i < 3; i++) {
        b.put<float>(o + 36 + 4 * i, bmin[i]);
        b.put<float>(o + 48 + 4 * i, bmax[i]);
    }
    b.put<float>(o + 60, brad);
    b.put<int16_t>(o + 64, -1);      // next variation
    b.put<uint16_t>(o + 66, 0);      // alias
    b.arr(0x1C, 1, o);

    // Animation lookup (by animation ID): Stand -> 0, the rest none.
    const int nlook = 160;
    o = b.reserve(nlook * 2);
    for (int i = 0; i < nlook; i++) b.put<int16_t>(o + 2 * i, i == 0 ? 0 : -1);
    b.arr(0x24, nlook, o);

    // Playable animation lookup: every animation falls back to Stand.
    const int nplay = 226;
    o = b.reserve(nplay * 4);
    b.arr(0x2C, nplay, o);

    // One static bone at the origin (108 bytes). A billboard has two: the first moves up and
    // down on a global sequence, the second, its child, turns to the camera.
    const int nbones = bb ? 2 : 1;
    b.align(4);
    uint32_t bone = b.reserve(108 * nbones);
    for (int i = 0; i < nbones; i++) {
        const uint32_t bo = bone + 108 * i;
        b.put<int32_t>(bo + 0, -1);             // key bone: none
        b.put<int16_t>(bo + 8, (int16_t)(i - 1)); // parent: none, or the first
        for (int t = 0; t < 3; t++) b.put<int16_t>(bo + 12 + 28 * t + 2, -1);
        if (bb) b.put<float>(bo + 104, bb->pivot);
    }
    b.arr(0x34, nbones, bone);
    if (bb) b.put<uint32_t>(bone + 108 + 4, 0x8); // spherical billboard
    if (bb && bb->bob > 0 && bb->keys >= 3) {
        b.put<uint32_t>(bone + 4, 0x200); // transformed
        o = b.add<uint32_t>(bb->periodMs);
        b.arr(0x14, 1, o); // global sequences
        const uint32_t track = bone + 12;
        b.put<uint16_t>(track, 1);    // linear
        b.put<int16_t>(track + 2, 0); // global sequence 0
        const uint32_t ts = b.reserve(4 * bb->keys), val = b.reserve(12 * bb->keys);
        for (int i = 0; i < bb->keys; i++) {
            const float u = (float)i / (float)(bb->keys - 1);
            b.put<uint32_t>(ts + 4 * i, (uint32_t)(u * (float)bb->periodMs + 0.5f));
            b.put<float>(val + 12 * i + 8, bb->bob * 0.5f * (1.0f - cosf(6.28318530718f * u)));
        }
        b.arr(track + 12, bb->keys, ts);
        b.arr(track + 20, bb->keys, val);
    }

    o = b.add<int16_t>(-1);          // key bone lookup
    b.arr(0x3C, 1, o);

    // Vertices (48 bytes).
    b.align(4);
    uint32_t verts = b.reserve(nv * 48);
    for (int i = 0; i < nv; i++) {
        const MV &p = mesh.v[i];
        uint32_t v = verts + i * 48;
        b.put<float>(v + 0, p.x);
        b.put<float>(v + 4, p.y);
        b.put<float>(v + 8, p.z);
        b.put<uint8_t>(v + 12, 255);              // bone weight 0
        if (bb) b.put<uint8_t>(v + 16, 1);        // the second bone
        b.put<float>(v + (bb ? 20 : 28), 1.0f);   // normal z; x for a billboard
        b.put<float>(v + 32, p.u);
        b.put<float>(v + 36, iconVertex(p) ? 0.5f : p.v);
        if (icon) {
            b.put<float>(v + 40, given.is[0] * p.x + given.is[1] * p.y + given.is[2]);
            b.put<float>(v + 44, given.it[0] * p.x + given.it[1] * p.y + given.it[2]);
        }
    }
    b.arr(0x44, nv, verts);

    // View (inline skin profile, 44 bytes) and its data.
    b.align(4);
    uint32_t view = b.reserve(44);
    b.arr(0x4C, 1, view);
    o = b.reserve(nv * 2);
    for (int i = 0; i < nv; i++) b.put<uint16_t>(o + 2 * i, (uint16_t)i);
    b.arr(view + 0, nv, o);
    o = b.reserve(nt * 2);
    for (int i = 0; i < nt; i++) b.put<uint16_t>(o + 2 * i, mesh.t[i]);
    b.arr(view + 8, nt, o);
    o = b.reserve(nv * 4);           // bone indices per vertex: all bone 0
    b.arr(view + 16, nv, o);
    b.align(4);
    const int nsub = icon ? 2 : 1;
    uint32_t sub = b.reserve(32 * nsub); // one submesh
    b.put<uint16_t>(sub + 6, (uint16_t)(icon ? iconV : nv));
    b.put<uint16_t>(sub + 10, (uint16_t)(icon ? iconT : nt));
    if (icon) {
        const uint32_t s2 = sub + 32;
        b.put<uint16_t>(s2 + 4, (uint16_t)iconV);
        b.put<uint16_t>(s2 + 6, (uint16_t)(nv - iconV));
        b.put<uint16_t>(s2 + 8, (uint16_t)iconT);
        b.put<uint16_t>(s2 + 10, (uint16_t)(nt - iconT));
        b.put<uint16_t>(s2 + 12, 1);
        b.put<uint16_t>(s2 + 16, 1);
    }
    b.put<uint16_t>(sub + 12, 1);    // bone count
    b.put<uint16_t>(sub + 16, 1);    // bone influences
    if (bb) {
        b.put<uint16_t>(sub + 18, 1);          // centre bone
        b.put<float>(sub + 28, bb->pivot);     // centre (the order of the transparent models)
    }
    b.arr(view + 24, nsub, sub);
    uint32_t batch = b.reserve(24 * nsub); // one batch (texture unit)
    b.put<uint8_t>(batch + 0, 0x10); // static texture
    b.put<uint16_t>(batch + 8, 0);   // color 0
    b.put<uint16_t>(batch + 14, 1);  // texture count
    if (icon) {
        const uint32_t b2 = batch + 24;
        b.put<uint8_t>(b2 + 0, 0x10);
        b.put<int8_t>(b2 + 1, 1);     // priority: over the shape
        b.put<uint16_t>(b2 + 4, 1);   // submesh
        b.put<uint16_t>(b2 + 6, 1);
        b.put<uint16_t>(b2 + 8, 1);   // colour 1
        b.put<uint16_t>(b2 + 10, 1);  // material 1
        b.put<uint16_t>(b2 + 14, 2);  // two textures: lookups 1 and 2
        b.put<uint16_t>(b2 + 16, 1);
        b.put<uint16_t>(b2 + 18, 1);
    }
    b.arr(view + 32, nsub, batch);
    // view + 40: bone count max, 0 like the marker models

    // Colors: one, static.
    b.align(4);
    uint32_t colors = b.reserve(56 * nsub);
    b.arr(0x54, nsub, colors);
    Vec rgb = {col.r, col.g, col.b};
    staticTrack(b, colors, rgb);
    staticTrack(b, colors + 28, (int16_t)(col.a * 32767.0f));
    if (icon) {
        staticTrack(b, colors + 56, icon->tint);
        staticTrack(b, colors + 56 + 28, (int16_t)0x7FFF);
    }

    // Texture.
    b.align(4);
    uint32_t tex = b.reserve(16 * nsub);
    size_t plen = strlen(texture) + 1;
    o = b.reserve((uint32_t)plen);
    memcpy(&b.d[o], texture, plen);
    b.arr(tex + 8, (uint32_t)plen, o);
    if (icon) {
        plen = strlen(icon->texture) + 1;
        o = b.reserve((uint32_t)plen);
        memcpy(&b.d[o], icon->texture, plen);
        b.arr(tex + 16 + 8, (uint32_t)plen, o);
    }
    b.arr(0x5C, nsub, tex);

    // Transparency: one, opaque.
    b.align(4);
    uint32_t transp = b.reserve(28);
    b.arr(0x64, 1, transp);
    staticTrack(b, transp, (int16_t)0x7FFF);

    o = b.add<int16_t>(-1);          // replaceable texture lookup
    b.arr(0x7C, 1, o);
    o = b.add<uint16_t>(0x17);       // material: unlit, unfogged, two-sided, no depth write
    b.add<uint16_t>(2);              //           alpha blend
    if (icon) b.add<uint16_t>(0x17), b.add<uint16_t>(icon->additive ? 4 : 2);
    b.arr(0x84, nsub, o);
    o = b.add<int16_t>(bb ? 1 : 0);  // bone lookup
    b.arr(0x8C, 1, o);
    const int nlk = icon ? 3 : 1;    // the icon's batch: lookups 1 and 2 = textures and coordinates 0 and 1
    o = b.add<int16_t>(0);           // texture lookup
    if (icon) b.add<int16_t>(0), b.add<int16_t>(1);
    b.arr(0x94, nlk, o);
    o = b.add<int16_t>(0);           // texture unit lookup
    if (icon) b.add<int16_t>(0), b.add<int16_t>(1);
    b.arr(0x9C, nlk, o);
    o = b.add<int16_t>(0);           // transparency lookup
    if (icon) b.add<int16_t>(0), b.add<int16_t>(0);
    b.arr(0xA4, nlk, o);
    o = b.add<int16_t>(-1);          // UV animation lookup: none
    if (icon) b.add<int16_t>(-1), b.add<int16_t>(-1);
    b.arr(0xAC, nlk, o);

    for (int i = 0; i < 3; i++) {
        b.put<float>(0xB4 + 4 * i, bmin[i]);
        b.put<float>(0xC0 + 4 * i, bmax[i]);
        b.put<float>(0xD0 + 4 * i, bmin[i]);
        b.put<float>(0xDC + 4 * i, bmax[i]);
    }
    b.put<float>(0xCC, brad);
    b.put<float>(0xE8, brad);
    return b.d;
}

// Alpha across the band, u = 0 (inner edge) .. 1 (outer edge): a faint glow
// rising to a bright outer line with a 1-texel soft edge.
inline uint8_t ringAlpha(float u) {
    float a;
    if (u > 0.97f) a = 0.55f;
    else if (u > 0.80f) a = 1.0f;
    else a = 0.15f + 0.6f * (u / 0.80f) * (u / 0.80f);
    return (uint8_t)(a * 255.0f + 0.5f);
}

inline std::vector<uint8_t> ringTexture() {
    const uint32_t W = 64, H = 4;
    Buf b;
    b.reserve(1172); // header with palette
    memcpy(&b.d[0], "BLP2", 4);
    b.put<uint32_t>(4, 1);
    b.put<uint8_t>(8, 1);  // palettized
    b.put<uint8_t>(9, 8);  // 8-bit alpha
    b.put<uint8_t>(10, 8);
    b.put<uint8_t>(11, 1); // mipmaps
    b.put<uint32_t>(12, W);
    b.put<uint32_t>(16, H);
    for (int i = 0; i < 256; i++) b.put<uint32_t>(148 + 4 * i, 0xFFFFFFFFu); // all white
    uint32_t w = W, h = H;
    for (int level = 0; level < 16; level++) {
        uint32_t n = w * h;
        uint32_t o = b.reserve(n * 2); // indices (all 0), then alpha
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) b.d[o + n + y * w + x] = ringAlpha(((float)x + 0.5f) / (float)w);
        b.put<uint32_t>(20 + 4 * level, o);
        b.put<uint32_t>(84 + 4 * level, n * 2);
        if (w == 1 && h == 1) break;
        if (w > 1) w /= 2;
        if (h > 1) h /= 2;
    }
    return b.d;
}

// --- Filled shapes ----------------------------------------------------------------------
// Circles (discs and donuts), cones and rectangles with a fill alpha and a brighter
// edge line. The alpha is in the vertex u (FILL_TEXTURE_PATH is a linear alpha ramp),
// the colour in the model, so any fill/edge pair shares one texture. Shapes point
// along +x (the model's facing). Model space: yards around the origin.

constexpr const char *FILL_TEXTURE_PATH = "Spells\\DPRingF.blp";
constexpr uint32_t FILL_W = 64;     // ramp texture width
constexpr float EDGE = 0.6f;        // edge band width, yards (inward)
constexpr float EDGE_SOLID = 0.35f; // part of the band at full edge alpha
constexpr float DRAPE_LIFT = 0.2f;  // above the sampled ground (spec.lift: another)
constexpr float LIFT_MAX = 5.0f;    // spec.lift at most
static_assert(DRAPE_LIFT == 0.2f, "Mesh::lift's default");
// 1.1: the edge bands' vertices are laid on the ground under each (a ray of their own),
// sampled on a world lattice of EDGE_SNAP yards (at most 0.18 yard from the vertex): the
// same points again for a shape fitted again a little further, or a fit cut short by the
// ray budget and made again next frame, so the ground cache answers them.
constexpr float EDGE_SNAP = 0.25f;
// ... and raised only by more than EDGE_RAISE_MIN (within the lift: float noise on a plane
// or a pebble changes no file).
constexpr float EDGE_RAISE_MIN = 0.05f;
constexpr int GRID_MAX = 33;        // ground samples per side, at most

enum Kind : char { CIRCLE = 'C', CONE = 'K', RECT = 'R' };

// circle: a = radius, b = inner radius (0: disc)
// cone:   a = radius, b = angle in degrees (centred on +x), c = inner radius
// rect:   a = length ahead (+x), b = length behind, c = width
// rot turns any of them around the origin (a cone with rot 180 points along -x).
struct ShapeSpec {
    char kind;
    float a, b, c;
    float r, g, bl; // colour 0..1
    float fill, edge; // alpha 0..1
    float rot;        // degrees, turns the whole shape around the origin (counter-clockwise, like facing)
    bool top;         // 0.9.59: drawn through walls (no depth test, m2patch_core.h); path suffix _T
    // 0.9.63 patterns, all off by default (the file is then the same as before):
    // stripes across the fill: `stripe` yards wide every stripe + stripeGap yards, lines at
    // stripeAngle degrees from across the shape's axis (0: across +x), alpha stripeFill;
    // a dashed edge: `dash` yards on, dashGap off; a fade: alpha fill at the shape's point
    // (rect: x = 0, circle / cone: the centre) to fillEnd at x = a (rect) or radius a.
    float stripe = 0, stripeGap = 0, stripeAngle = 0, stripeFill = 0;
    float dash = 0, dashGap = 0;
    float fillEnd = -1; // < 0: no fade
    // 1.1 line of sight (losradii_core.h), circles and cones only; all 0 when off (the
    // file is then the same as before). Each direction's radius stops at the first thing
    // a CWorld::Intersect ray from the eyes (losFrom above the shape's point) to a target
    // standing on the ground there (losTo above it) runs into.
    bool los = false;
    int losRays = 0;       // directions per full turn, 16..96 (normalized; asked 0: from the radius)
    float losFrom = 0;     // eye height, yards; 0: the unit's collision height (2 for DP_SpawnGroundShape)
    float losTo = 0;       // target height above the ground, yards; 0: the local player's collision height
    uint32_t losFlags = 0; // CWorld::Intersect flags (normalized: LOS_DEFAULT_FLAGS when not given)
    // 1.1, any shape: ground more than zCut yards above or below the shape's point is not
    // drawn (fill and edge alpha 0 there, after draping). 0: off.
    float zCut = 0;
    // 1.1, draped shapes: height above the ground, yards (0.1-5); 0: DRAPE_LIFT.
    float lift = 0;
    // 1.1 merge (shapemerge_core.h): shapes of one addon with the same non-zero group draw
    // their union. Not in the file name (the flat shape is the same); 0: off.
    uint32_t merge = 0;
    // 1.1 fadeIn (needs fillEnd): the fade measured from the shape's contour instead of its
    // point: alpha fillEnd on the contour (its outer edge, line of sight outline, hole, a
    // cone's or a rect's sides) down to fill fadeIn yards inside (contourDepth). Merged: from
    // its group's outline (shapemerge::fadeFill). 0: off (the fade from the point, as before).
    float fadeIn = 0;
    // 1.2: a spell icon melted in the shape (addIcon). Not in the file name: shapepath::iconKey.
    // icon: its texture, a game path ("": none; the other fields are then all 0). It lies in the
    // largest circle the shape holds (iconCircle), iconSize times as large; its alpha, iconAlpha,
    // falls to 0 over iconFade yards towards its own round edge and the shape's contour.
    char icon[128] = {};
    float iconSize = 0, iconAlpha = 0, iconFade = 0;
    float iconTurn = 0;                   // degrees from the shape's +x to the icon's top
    float iconR = 0, iconG = 0, iconB = 0; // multiplies its colours
    bool iconAdd = false;                 // added to the ground's light, else blended over it
    // Asked with the spec: the top away from the camera (iconTurn is then found at the spawn or
    // the update, models.cpp), and turned by this much (degrees).
    bool iconFace = false;
    float iconRotation = 0;
};

// 1.1: CWorld::Intersect (0x672170) flags. The server's aggro line of sight (vmaps: WMO
// and M2 collision, plus game objects) ignores the terrain: 0x100111 less 0x100.
constexpr uint32_t LOS_DEFAULT_FLAGS = 0x100011; // M2 collision, WMO collision, entities
// Flags a spec may ask: M2 and WMO collision / render, terrain, liquid, entities. Not the
// camera's others (0x100171 has 0x40: UnitXP_SP3 saw crashes with it in some dungeons).
constexpr uint32_t LOS_ALLOWED_FLAGS = 0x120133;
constexpr int LOS_RAYS_MIN = 16, LOS_RAYS_MAX = 96;
// Directions for a radius when not given: one every 2.5 yards of rim, 24 to 64.
inline int losAutoRays(float radius) {
    int k = (int)ceilf(6.28318530718f * radius / 2.5f - 1e-4f);
    return k < 24 ? 24 : k > 64 ? 64 : k;
}

// Texture coordinate whose ramp texel has alpha `a`.
inline float alphaU(float a) {
    a = a < 0 ? 0 : a > 1 ? 1 : a;
    return (0.5f + a * (float)(FILL_W - 1)) / (float)FILL_W;
}

// Rows of equal length joined as quads; alpha per row.
inline void addRows(Mesh &m, const std::vector<std::vector<Pt>> &rows, const std::vector<float> &alpha) {
    if (rows.size() < 2) return;
    uint32_t n = (uint32_t)rows[0].size(), first = (uint32_t)m.v.size();
    if (n < 2) return;
    if (first + rows.size() * n > 65535) {
        m.full = true;
        return;
    }
    for (size_t k = 0; k < rows.size(); k++)
        for (uint32_t i = 0; i < n; i++)
            m.v.push_back({rows[k][i].x, rows[k][i].y, 0.0f, alphaU(alpha[k]), (float)i / (float)(n - 1)});
    for (uint32_t k = 0; k + 1 < rows.size(); k++)
        for (uint32_t i = 0; i + 1 < n; i++) {
            uint16_t a0 = (uint16_t)(first + k * n + i), a1 = (uint16_t)(a0 + 1);
            uint16_t c0 = (uint16_t)(a0 + n), c1 = (uint16_t)(c0 + 1);
            for (uint16_t q : {a0, a1, c1, a0, c1, c0}) m.t.push_back(q);
        }
}

inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
inline float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// Arc points from angle a0 to a1 at radius r.
inline std::vector<Pt> arc(float r, float a0, float a1, int n) {
    std::vector<Pt> p;
    for (int i = 0; i <= n; i++) {
        float a = a0 + (a1 - a0) * (float)i / (float)n;
        p.push_back({cosf(a) * r, sinf(a) * r});
    }
    return p;
}

// Edge band along a polyline: rows at offsets 0, EDGE_SOLID, 1 (times the band width w)
// toward `inward`.
inline void edgeBand(Mesh &m, const std::vector<Pt> &line, const std::vector<Pt> &inward, float e, float w) {
    if (e <= 0) return;
    std::vector<std::vector<Pt>> rows(3);
    const float off[3] = {0.0f, w * EDGE_SOLID, w};
    for (int k = 0; k < 3; k++)
        for (size_t i = 0; i < line.size(); i++)
            rows[k].push_back({line[i].x + inward[i].x * off[k], line[i].y + inward[i].y * off[k]});
    addRows(m, rows, {e, e, 0.0f});
}

// 0.9.63: the edge band in dashes of `dash` yards every dash + gap along the line.
// The spacing is stretched a little to fit: a closed line (a full circle) holds a
// whole number of dashes and gaps, an open one (a side, an arc) starts and ends on a
// dash, so corners are marked. Each dash keeps the line's points inside it (the
// ground fit needs them).
inline void dashedBand(Mesh &m, const std::vector<Pt> &line, const std::vector<Pt> &inward, float e, float w,
                       float dash, float gap, bool closed) {
    if (e <= 0) return;
    size_t n = line.size();
    std::vector<float> len(n, 0.0f);
    for (size_t i = 1; i < n; i++) len[i] = len[i - 1] + hypotf(line[i].x - line[i - 1].x, line[i].y - line[i - 1].y);
    float total = n ? len[n - 1] : 0, period = dash + gap;
    if (dash <= 0 || n < 2 || total <= dash + gap * 0.5f) return edgeBand(m, line, inward, e, w);
    int count;
    float k;
    if (closed) {
        int np = std::max(1, (int)lroundf(total / period));
        k = total / ((float)np * period), count = np;
    } else {
        int np = std::max(0, (int)lroundf((total - dash) / period));
        k = total / ((float)np * period + dash), count = np + 1;
    }
    const float d = dash * k, p = period * k;
    size_t seg = 0;
    auto at = [&](float t, Pt *pt, Pt *in) {
        while (seg + 2 < n && len[seg + 1] < t) seg++;
        float sl = len[seg + 1] - len[seg], f = sl > 0 ? clamp01((t - len[seg]) / sl) : 0.0f;
        *pt = {line[seg].x + (line[seg + 1].x - line[seg].x) * f, line[seg].y + (line[seg + 1].y - line[seg].y) * f};
        Pt v = {inward[seg].x + (inward[seg + 1].x - inward[seg].x) * f,
                inward[seg].y + (inward[seg + 1].y - inward[seg].y) * f};
        float vl = hypotf(v.x, v.y);
        *in = vl > 1e-6f ? Pt{v.x / vl, v.y / vl} : inward[seg];
    };
    for (int j = 0; j < count; j++) {
        float from = (float)j * p, to = fminf(from + d, total);
        std::vector<Pt> sl, si;
        Pt pt, in;
        at(from, &pt, &in);
        sl.push_back(pt), si.push_back(in);
        for (size_t i = 0; i < n; i++)
            if (len[i] > from + 1e-4f && len[i] < to - 1e-4f) sl.push_back(line[i]), si.push_back(inward[i]);
        at(to, &pt, &in);
        sl.push_back(pt), si.push_back(in);
        edgeBand(m, sl, si, e, w);
    }
}

inline void arcEdge(Mesh &m, float r, float a0, float a1, int n, bool toCentre, float e, float w, float dash = 0,
                    float gap = 0, bool closed = false) {
    std::vector<Pt> line = arc(r, a0, a1, n), in;
    for (int i = 0; i <= n; i++) {
        float a = a0 + (a1 - a0) * (float)i / (float)n, s = toCentre ? -1.0f : 1.0f;
        in.push_back({cosf(a) * s, sinf(a) * s});
    }
    dashedBand(m, line, in, e, w, dash, gap, closed);
}

inline void segEdge(Mesh &m, Pt p, Pt q, Pt inward, int n, float e, float w, float dash = 0, float gap = 0) {
    std::vector<Pt> line, in;
    for (int i = 0; i <= n; i++) {
        float t = (float)i / (float)n;
        line.push_back({p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t});
        in.push_back(inward);
    }
    dashedBand(m, line, in, e, w, dash, gap, false);
}

// --- 0.9.63: fill patterns -----------------------------------------------------------------
// Done in the mesh, not in a texture: the alpha is already per vertex (u on the ramp
// texture), one texture and one batch serve every shape, and a fade combines with the
// stripes for free. A stripe side is a cut through the fill's quads with separate
// vertices on each side, so it stays sharp at any distance (a texture would blur it).

inline bool hasStripes(const ShapeSpec &s) { return s.stripe > 0 && s.stripe + s.stripeGap > 0; }
inline bool hasFade(const ShapeSpec &s) { return s.fillEnd >= 0; }
// 1.1: the fade from the contour (spec.fadeIn).
inline bool hasFadeIn(const ShapeSpec &s) { return s.fadeIn > 0 && s.fillEnd >= 0; }

struct Outline;
inline float contourDepth(char kind, float a, float b, float c, const Outline *o, float x, float y);

// 1.1 (fadeIn): the fill's alpha `depth` yards inside the contour: fillEnd on it, fill from
// fadeIn yards in.
inline float fadeAlpha(const ShapeSpec &s, float depth) {
    return s.fillEnd + (s.fill - s.fillEnd) * clamp01(depth / s.fadeIn);
}

// Fill alpha at p (shape space, before rot): fill at the point, fillEnd at the far end.
// 1.1 fadeIn: by the depth inside the contour (o: the line of sight outline).
inline float fillAt(const ShapeSpec &s, Pt p, const Outline *o = nullptr) {
    if (!hasFade(s)) return s.fill;
    if (hasFadeIn(s)) return fadeAlpha(s, contourDepth(s.kind, s.a, s.b, s.c, o, p.x, p.y));
    float t = s.kind == RECT ? (s.a > 0 ? p.x / s.a : 0.0f) : (s.a > 0 ? sqrtf(p.x * p.x + p.y * p.y) / s.a : 0.0f);
    return s.fill + (s.fillEnd - s.fill) * clamp01(t);
}
// A stripe keeps its contrast with the fill around it as the fill fades.
inline float stripeAt(const ShapeSpec &s, Pt p, const Outline *o = nullptr) {
    return clamp01(fillAt(s, p, o) + s.stripeFill - s.fill);
}

struct StripeLines {
    float nx, ny, w, period; // d = p . n; a stripe where d is within w / 2 of a multiple of period
    float d(Pt p) const { return p.x * nx + p.y * ny; }
    bool in(float dd) const {
        float f = dd + w / 2;
        f -= floorf(f / period) * period;
        return f < w;
    }
};

inline StripeLines stripeLines(const ShapeSpec &s) {
    float a = s.stripeAngle * 3.14159265359f / 180.0f;
    return {cosf(a), sinf(a), s.stripe, s.stripe + s.stripeGap};
}

// The part of a convex polygon on one side of the line d = b.
inline std::vector<Pt> clipSide(const std::vector<Pt> &poly, const StripeLines &st, float b, bool below) {
    std::vector<Pt> out;
    for (size_t i = 0; i < poly.size(); i++) {
        Pt p = poly[i], q = poly[(i + 1) % poly.size()];
        float dp = st.d(p) - b, dq = st.d(q) - b;
        if (!below) dp = -dp, dq = -dq;
        if (dp <= 0) out.push_back(p);
        if ((dp < 0 && dq > 0) || (dp > 0 && dq < 0)) {
            float t = dp / (dp - dq);
            out.push_back({p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t});
        }
    }
    return out;
}

// One piece of the fill, all on one side of every stripe line: its own vertices.
inline void addPiece(Mesh &m, const ShapeSpec &s, const StripeLines &st, const std::vector<Pt> &poly,
                     const Outline *o = nullptr) {
    if (poly.size() < 3 || m.full) return;
    float area = 0, cx = 0, cy = 0;
    for (size_t i = 0; i < poly.size(); i++) {
        const Pt &p = poly[i], &q = poly[(i + 1) % poly.size()];
        area += p.x * q.y - q.x * p.y;
        cx += p.x, cy += p.y;
    }
    if (fabsf(area) < 1e-5f) return;
    bool stripe = st.in(st.d({cx / (float)poly.size(), cy / (float)poly.size()}));
    float amax = 0;
    for (const Pt &p : poly) amax = fmaxf(amax, stripe ? stripeAt(s, p, o) : fillAt(s, p, o));
    if (amax < 0.5f / 255.0f) return; // nothing to see: no vertices spent
    uint32_t first = (uint32_t)m.v.size();
    if (first + poly.size() > 65535) {
        m.full = true;
        return;
    }
    for (const Pt &p : poly) m.v.push_back({p.x, p.y, 0.0f, alphaU(stripe ? stripeAt(s, p, o) : fillAt(s, p, o)), 0.5f});
    for (uint32_t i = 1; i + 1 < poly.size(); i++)
        for (uint32_t k : {0u, i, i + 1}) m.t.push_back((uint16_t)(first + k));
}

// 1.1 (fadeIn, no stripes): the fill's quads with an alpha to see, alpha per vertex from the
// depth inside the contour; only the vertices they use (a halo with fill 0: a band along the
// contour, no vertex in the empty middle, so no ground sample spent there either).
inline void addFadeInFill(Mesh &m, const ShapeSpec &s, const std::vector<std::vector<Pt>> &rows, const Outline *o) {
    const size_t n = rows[0].size(), nr = rows.size();
    std::vector<float> al(nr * n);
    for (size_t k = 0; k < nr; k++)
        for (size_t i = 0; i < n; i++) al[k * n + i] = fillAt(s, rows[k][i], o);
    std::vector<int32_t> idx(nr * n, -1);
    const float none = 0.5f / 255.0f;
    auto vert = [&](size_t j) -> int32_t {
        if (idx[j] < 0) {
            if (m.v.size() >= 65535) return m.full = true, -1;
            const Pt &p = rows[j / n][j % n];
            idx[j] = (int32_t)m.v.size();
            m.v.push_back({p.x, p.y, 0.0f, alphaU(al[j]), (float)(j % n) / (float)(n - 1)});
        }
        return idx[j];
    };
    for (size_t k = 0; k + 1 < nr; k++)
        for (size_t i = 0; i + 1 < n; i++) {
            const size_t a0 = k * n + i, a1 = a0 + 1, c0 = a0 + n, c1 = c0 + 1;
            // The quad's diagonal along the fade's fold (a rect's corner, a cone's side meeting
            // its arc): the one whose middle is drawn nearer its true alpha.
            auto off = [&](size_t p, size_t q) {
                const Pt &x = rows[p / n][p % n], &y = rows[q / n][q % n];
                return fabsf(fillAt(s, Pt{(x.x + y.x) * 0.5f, (x.y + y.y) * 0.5f}, o) - (al[p] + al[q]) * 0.5f);
            };
            const bool other = (al[a0] >= none || al[a1] >= none || al[c0] >= none || al[c1] >= none) &&
                               off(a1, c0) < off(a0, c1) - 1e-3f;
            const size_t tri[2][3] = {{a0, a1, other ? c0 : c1}, {other ? a1 : a0, c1, c0}};
            for (const auto &q : tri) {
                if (al[q[0]] < none && al[q[1]] < none && al[q[2]] < none) continue; // nothing to see
                const Pt &p = rows[q[0] / n][q[0] % n], &r = rows[q[1] / n][q[1] % n], &t = rows[q[2] / n][q[2] % n];
                if (fabsf((r.x - p.x) * (t.y - p.y) - (r.y - p.y) * (t.x - p.x)) < 1e-6f) continue; // no area
                const int32_t x = vert(q[0]), y = vert(q[1]), z = vert(q[2]);
                if (m.full) return;
                for (int32_t w : {x, y, z}) m.t.push_back((uint16_t)w);
            }
        }
}

// The fill from rows of points (quads between them), with the fade and the stripes.
// o (1.1, fadeIn): the line of sight outline the rows follow.
inline void addFill(Mesh &m, const ShapeSpec &s, const std::vector<std::vector<Pt>> &rows, bool stripes,
                    const Outline *o = nullptr) {
    if (!stripes && !hasFade(s)) {
        addRows(m, rows, std::vector<float>(rows.size(), s.fill)); // as before 0.9.63
        return;
    }
    if (rows.size() < 2 || rows[0].size() < 2) return;
    const size_t n = rows[0].size();
    if (!stripes && hasFadeIn(s)) return addFadeInFill(m, s, rows, o);
    if (!stripes) { // fade only: shared vertices, alpha per vertex
        uint32_t first = (uint32_t)m.v.size();
        if (first + rows.size() * n > 65535) {
            m.full = true;
            return;
        }
        for (size_t k = 0; k < rows.size(); k++)
            for (size_t i = 0; i < n; i++)
                m.v.push_back({rows[k][i].x, rows[k][i].y, 0.0f, alphaU(fillAt(s, rows[k][i])), (float)i / (float)(n - 1)});
        for (uint32_t k = 0; k + 1 < rows.size(); k++)
            for (uint32_t i = 0; i + 1 < n; i++) {
                uint16_t a0 = (uint16_t)(first + k * n + i), a1 = (uint16_t)(a0 + 1);
                uint16_t c0 = (uint16_t)(a0 + n), c1 = (uint16_t)(c0 + 1);
                for (uint16_t q : {a0, a1, c1, a0, c1, c0}) m.t.push_back(q);
            }
        return;
    }
    const StripeLines st = stripeLines(s);
    for (size_t k = 0; k + 1 < rows.size(); k++)
        for (size_t i = 0; i + 1 < n; i++) {
            std::vector<Pt> poly;
            for (Pt p : {rows[k][i], rows[k][i + 1], rows[k + 1][i + 1], rows[k + 1][i]})
                if (poly.empty() || fabsf(p.x - poly.back().x) + fabsf(p.y - poly.back().y) > 1e-5f) poly.push_back(p);
            if (poly.size() > 1 && fabsf(poly[0].x - poly.back().x) + fabsf(poly[0].y - poly.back().y) <= 1e-5f)
                poly.pop_back();
            if (poly.size() < 3) continue;
            float lo = 1e30f, hi = -1e30f;
            for (const Pt &p : poly) lo = fminf(lo, st.d(p)), hi = fmaxf(hi, st.d(p));
            // The stripe sides crossing this quad, in order: cut there.
            std::vector<float> cuts;
            for (int j = (int)floorf((lo - st.w) / st.period); (float)j * st.period - st.w / 2 < hi; j++)
                for (float b : {(float)j * st.period - st.w / 2, (float)j * st.period + st.w / 2})
                    if (b > lo + 1e-4f && b < hi - 1e-4f) cuts.push_back(b);
            std::sort(cuts.begin(), cuts.end());
            for (float b : cuts) {
                addPiece(m, s, st, clipSide(poly, st, b, true), o);
                poly = clipSide(poly, st, b, false);
            }
            addPiece(m, s, st, poly, o);
            if (m.full) return;
        }
}

// Sample spacing for a draped shape of this extent (yards): at most GRID_MAX per side.
// The grid is aligned to the world (multiples of the step), which can add a cell per
// side, hence GRID_MAX - 2. Rounded up to 1/8 yard so shapes of close sizes share cells
// in the ground cache (groundcache_core.h).
inline float drapeStep(float extent) {
    float raw = fmaxf(1.0f, 2.0f * extent / (float)(GRID_MAX - 2));
    return ceilf(raw * 8.0f - 1e-3f) / 8.0f;
}

inline float shapeExtent(const ShapeSpec &s) {
    if (s.kind == RECT) return sqrtf(fmaxf(s.a, s.b) * fmaxf(s.a, s.b) + s.c * s.c / 4.0f);
    return s.a;
}

// 1.1: the outer radius of a circle or cone by direction (line of sight, losradii_core.h):
// samples at angles a (shape space, radians in [0, 2 pi), ascending), around the turn.
// Between two samples at the full radius: the arc; else the straight line between the two
// points (a wall between two cut directions is drawn on the wall, not bulging past it).
// Empty: the spec's radius everywhere.
struct Outline {
    std::vector<float> a, r;
    float full = 0; // the uncut radius
    bool empty() const { return a.empty(); }
    // < 0 when empty.
    float at(float ang) const {
        const float TAU = 6.28318530718f;
        const size_t n = a.size();
        if (n == 0) return -1;
        if (n == 1) return r[0];
        ang -= floorf(ang / TAU) * TAU;
        size_t i1 = (size_t)(std::upper_bound(a.begin(), a.end(), ang) - a.begin());
        size_t i0 = (i1 + n - 1) % n;
        i1 %= n;
        float span = a[i1] - a[i0], d = ang - a[i0];
        if (span <= 0) span += TAU;
        if (d < 0) d += TAU;
        d = fminf(d, span);
        const float r0 = r[i0], r1 = r[i1];
        if ((r0 < full - 1e-3f || r1 < full - 1e-3f) && span < 3.0f && span > 1e-6f) {
            // The ray at d from sample 0 meets the segment between the two points there.
            float den = r0 * sinf(d) + r1 * sinf(span - d);
            if (den > 1e-6f) return r0 * r1 * sinf(span) / den;
        }
        return r0 + (r1 - r0) * clamp01(span > 1e-6f ? d / span : 0.0f);
    }
    // Two outlines with the same hash draw the same shape (radii to 1/20 yard).
    uint64_t hash() const {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < a.size(); i++) {
            h = (h ^ (uint32_t)(int32_t)floorf(a[i] * 4096.0f + 0.5f)) * 1099511628211ull;
            h = (h ^ (uint32_t)(int32_t)floorf(r[i] * 20.0f + 0.5f)) * 1099511628211ull;
        }
        return h;
    }
};

// 1.1 (fadeIn): how far point (x, y) (shape space, before rot) is inside the shape's
// contour, yards; < 0 outside. The least of: to the outer edge (o: the line of sight outline,
// along the radius: the rows of the fill follow it so), to the hole's edge, to a cone's sides,
// to a rect's sides. Shared with shapemerge (the others' depths), so a merged fill's alpha is
// the same function on both sides of a seam.
inline float contourDepth(char kind, float a, float b, float c, const Outline *o, float x, float y) {
    if (kind == RECT) return fminf(fminf(x + b, a - x), c * 0.5f - fabsf(y));
    const float d = sqrtf(x * x + y * y), ri = kind == CIRCLE ? b : c;
    float ro = a;
    const bool cone = kind == CONE && b < 360.0f - 1e-3f;
    const float ang = (o && !o->empty()) || cone ? atan2f(y, x) : 0.0f;
    if (o && !o->empty()) {
        const float r = o->at(ang);
        if (r >= 0) ro = fminf(fmaxf(r, ri), a);
    }
    float dep = ro - d;
    if (ri > 0) dep = fminf(dep, d - ri);
    if (cone) {
        // To the nearer side: d sin(angle inside it), or to the point once past a right angle.
        const float half = fminf(fmaxf(b, 1.0f), 360.0f) * 3.14159265359f / 360.0f;
        const float in = half - fabsf(ang);
        dep = fminf(dep, in >= 1.57079632679f ? d : d * sinf(in));
    }
    return dep;
}

// Inward unit normals of a polyline whose points go counter-clockwise around the origin
// (the left side): per point, the mean of its two segments' normals. closed: the last
// point is the first again.
inline std::vector<Pt> polylineInward(const std::vector<Pt> &p, bool closed) {
    const size_t n = p.size();
    std::vector<Pt> seg(n > 1 ? n - 1 : 0), in(n);
    for (size_t i = 0; i + 1 < n; i++) {
        float tx = p[i + 1].x - p[i].x, ty = p[i + 1].y - p[i].y, l = hypotf(tx, ty);
        seg[i] = l > 1e-5f ? Pt{-ty / l, tx / l} : Pt{0, 0};
    }
    for (size_t i = 0; i < n; i++) {
        Pt a = {0, 0}, b = {0, 0};
        if (i > 0) a = seg[i - 1];
        else if (closed && n > 2) a = seg[n - 2];
        if (i + 1 < n) b = seg[i];
        else if (closed && n > 2) b = seg[0];
        Pt v = {a.x + b.x, a.y + b.y};
        float l = hypotf(v.x, v.y), pl = hypotf(p[i].x, p[i].y);
        if (l > 1e-4f) in[i] = {v.x / l, v.y / l};
        else in[i] = pl > 1e-5f ? Pt{-p[i].x / pl, -p[i].y / pl} : Pt{-1, 0}; // toward the centre
    }
    return in;
}

// The flat mesh (z = 0). step > 0: no sample spacing larger than step (for draping).
// stripes false: the fill without them (the fallback when they do not fit).
// o (1.1, circles and cones): the outer radius by direction (line of sight).
inline Mesh buildShape(const ShapeSpec &s, float step, bool stripes, const Outline *o = nullptr) {
    const float PI = 3.14159265359f;
    Mesh m;
    // 0.9.63: a fill to draw at all: the plain fill, its fade, or the stripes alone.
    const bool fill = s.fill > 0 || (hasFade(s) && s.fillEnd > 0) || (stripes && s.stripeFill > 0);
    auto pieces = [&](float len, int flat) { return step > 0 ? clampi((int)ceilf(len / step), flat, 256) : flat; };
    // 1.1 fadeIn: rows fadeIn inside the contour too (the fade's end is a row: exact on the
    // rows). The quads with nothing to see are left out (addFadeInFill): a halo with fill 0 is
    // a band along the contour.
    const bool fadeIn = hasFadeIn(s);
    const float fin = fadeIn ? s.fadeIn : 0.0f;
    if (s.kind == CIRCLE || s.kind == CONE) {
        float ro = s.a, ri = s.kind == CIRCLE ? s.b : s.c;
        float span = s.kind == CONE ? fminf(fmaxf(s.b, 1.0f), 360.0f) * PI / 180.0f : 2 * PI;
        bool full = span >= 2 * PI - 1e-4f;
        float a0 = full ? 0.0f : -span / 2, a1 = full ? 2 * PI : span / 2;
        // 1.1 fadeIn: the fill's rows at angles as, from ri out to rout (per angle), sorted per angle.
        auto fadeRows = [&](const std::vector<float> &as, const std::vector<float> &rout) {
            int nr = pieces(ro - ri, 1);
            if (!full) nr = clampi(std::max(nr, (int)ceilf((ro - ri) / fin - 1e-3f)), 1, 256);
            std::vector<float> lv;
            std::vector<std::vector<Pt>> rows(nr + 1 + (ri > 0 ? 2 : 1));
            for (size_t i = 0; i < as.size(); i++) {
                const float rmax = rout[i];
                lv.clear();
                for (int k = 0; k <= nr; k++) lv.push_back(ri + (rmax - ri) * (float)k / (float)nr);
                lv.push_back(fmaxf(rmax - fin, ri));
                if (ri > 0) lv.push_back(fminf(ri + fin, rmax));
                std::sort(lv.begin(), lv.end());
                const float c = cosf(as[i]), sn = sinf(as[i]);
                for (size_t k = 0; k < lv.size(); k++) rows[k].push_back({c * lv[k], sn * lv[k]});
            }
            return rows;
        };
        // The edge band fits in the shape: half the width each when there are two edges.
        const float bw = fminf(EDGE, (ro - ri) / (ri >= 0.05f ? 2.0f : 1.0f));
        // Flat: 128 around a full circle. Draped: one per sample step, at least 64 around.
        int seg = step > 0 ? clampi(std::max((int)ceilf(span * ro / step), (int)ceilf(64.0f * span / (2 * PI))), 8, 256)
                           : clampi((int)ceilf(128.0f * span / (2 * PI)), 8, 128);
        if (o && !o->empty()) {
            // 1.1: the outer edge at the outline's radius. Points at the same angles as
            // without one, plus the outline's own samples (its corners stay sharp).
            std::vector<float> angs;
            for (int i = 0; i <= seg; i++) angs.push_back(a0 + (a1 - a0) * (float)i / (float)seg);
            for (float x : o->a) {
                float y = x - floorf((x - a0) / (2 * PI)) * 2 * PI; // into [a0, a0 + 2 pi)
                if (y > a0 + 1e-4f && y < a1 - 1e-4f) angs.push_back(y);
            }
            std::sort(angs.begin(), angs.end());
            std::vector<float> as, rr;
            std::vector<Pt> outer;
            for (float a : angs) {
                if (!as.empty() && a - as.back() <= 1e-4f) continue;
                float r = o->at(a);
                r = r < 0 ? ro : fminf(fmaxf(r, ri), ro);
                as.push_back(a), rr.push_back(r);
                outer.push_back({cosf(a) * r, sinf(a) * r});
            }
            if (fill && fadeIn) {
                addFill(m, s, fadeRows(as, rr), stripes, o);
            } else if (fill) {
                int nr = pieces(ro - ri, 1);
                std::vector<std::vector<Pt>> rows(nr + 1);
                for (int k = 0; k <= nr; k++)
                    for (size_t i = 0; i < as.size(); i++) {
                        float r = ri + (rr[i] - ri) * (float)k / (float)nr;
                        rows[k].push_back({cosf(as[i]) * r, sinf(as[i]) * r});
                    }
                addFill(m, s, rows, stripes);
            }
            m.fillEnd = (uint32_t)m.t.size(), m.fillVerts = (uint32_t)m.v.size();
            // The edge band narrows where the outline comes closer to the inner radius than its width.
            std::vector<Pt> in = polylineInward(outer, full);
            for (size_t i = 0; i < in.size(); i++) {
                float k = bw > 0 ? clamp01((rr[i] - ri) / bw) : 0.0f;
                in[i].x *= k, in[i].y *= k;
            }
            dashedBand(m, outer, in, s.edge, bw, s.dash, s.dashGap, full);
            if (ri >= 0.05f) arcEdge(m, ri, a0, a1, seg, false, s.edge, bw, s.dash, s.dashGap, full);
            if (!full) {
                int ns = pieces(ro - ri, 1);
                Pt d0 = {cosf(a0), sinf(a0)}, d1 = {cosf(a1), sinf(a1)};
                // A side's band, bw wide toward the inside, stays within the outline where it
                // meets it at a slant (a wall): its end comes in until its inner corner fits.
                auto sideEnd = [&](float a, float r, float sign) {
                    for (int it = 0; it < 4 && r > ri; it++) {
                        float lim = o->at(a + sign * atan2f(bw, r));
                        lim = lim < 0 ? ro : lim;
                        if (r * r + bw * bw <= lim * lim + 1e-4f) break;
                        r = sqrtf(fmaxf(lim * lim - bw * bw, ri * ri));
                    }
                    return r;
                };
                float r0 = sideEnd(a0, rr.front(), 1.0f), r1 = sideEnd(a1, rr.back(), -1.0f);
                if (r0 - ri > 0.05f)
                    segEdge(m, {d0.x * ri, d0.y * ri}, {d0.x * r0, d0.y * r0}, {-d0.y, d0.x}, ns, s.edge, bw, s.dash,
                            s.dashGap);
                if (r1 - ri > 0.05f)
                    segEdge(m, {d1.x * ri, d1.y * ri}, {d1.x * r1, d1.y * r1}, {d1.y, -d1.x}, ns, s.edge, bw, s.dash,
                            s.dashGap);
            }
        } else {
            if (fill && fadeIn) {
                std::vector<float> as, rout(seg + 1, ro);
                for (int i = 0; i <= seg; i++) as.push_back(a0 + (a1 - a0) * (float)i / (float)seg);
                addFill(m, s, fadeRows(as, rout), stripes);
            } else if (fill) {
                int nr = pieces(ro - ri, 1);
                std::vector<std::vector<Pt>> rows;
                for (int k = 0; k <= nr; k++) rows.push_back(arc(ri + (ro - ri) * (float)k / (float)nr, a0, a1, seg));
                addFill(m, s, rows, stripes);
            }
            m.fillEnd = (uint32_t)m.t.size(), m.fillVerts = (uint32_t)m.v.size();
            arcEdge(m, ro, a0, a1, seg, true, s.edge, bw, s.dash, s.dashGap, full);
            if (ri >= 0.05f) arcEdge(m, ri, a0, a1, seg, false, s.edge, bw, s.dash, s.dashGap, full);
            if (!full) {
                int ns = pieces(ro - ri, 1);
                Pt d0 = {cosf(a0), sinf(a0)}, d1 = {cosf(a1), sinf(a1)};
                segEdge(m, {d0.x * ri, d0.y * ri}, {d0.x * ro, d0.y * ro}, {-d0.y, d0.x}, ns, s.edge, bw, s.dash, s.dashGap);
                segEdge(m, {d1.x * ri, d1.y * ri}, {d1.x * ro, d1.y * ro}, {d1.y, -d1.x}, ns, s.edge, bw, s.dash, s.dashGap);
            }
        }
    } else {
        float x0 = -s.b, x1 = s.a, h = s.c / 2;
        int nx = pieces(x1 - x0, 1), ny = pieces(s.c, 1);
        const float bw = fminf(EDGE, fminf(s.c, x1 - x0) / 2);
        if (fill && fadeIn) { // 1.1: columns and rows fadeIn inside each side
            auto lines = [&](float lo, float hi, int n) {
                std::vector<float> l;
                for (int i = 0; i <= n; i++) l.push_back(lo + (hi - lo) * (float)i / (float)n);
                for (float x : {lo + fin, hi - fin})
                    if (x > lo + 1e-3f && x < hi - 1e-3f) l.push_back(x);
                std::sort(l.begin(), l.end());
                l.erase(std::unique(l.begin(), l.end(), [](float p, float q) { return q - p < 1e-3f; }), l.end());
                return l;
            };
            const std::vector<float> xs = lines(x0, x1, nx), ys = lines(-h, h, ny);
            std::vector<std::vector<Pt>> rows;
            for (float y : ys) {
                std::vector<Pt> row;
                for (float x : xs) row.push_back({x, y});
                rows.push_back(row);
            }
            addFill(m, s, rows, stripes);
        } else if (fill) {
            std::vector<float> xs;
            for (int i = 0; i <= nx; i++) xs.push_back(x0 + (x1 - x0) * (float)i / (float)nx);
            // A fade starts at the point (x = 0): a column there when the rect reaches behind.
            if (hasFade(s) && x0 < -1e-3f && x1 > 1e-3f) {
                bool have = false;
                for (float x : xs) have |= fabsf(x) < 1e-3f;
                if (!have) xs.insert(std::upper_bound(xs.begin(), xs.end(), 0.0f), 0.0f);
            }
            std::vector<std::vector<Pt>> rows;
            for (int k = 0; k <= ny; k++) {
                std::vector<Pt> row;
                for (float x : xs) row.push_back({x, -h + s.c * (float)k / (float)ny});
                rows.push_back(row);
            }
            addFill(m, s, rows, stripes);
        }
        m.fillEnd = (uint32_t)m.t.size(), m.fillVerts = (uint32_t)m.v.size();
        segEdge(m, {x0, -h}, {x1, -h}, {0, 1}, nx, s.edge, bw, s.dash, s.dashGap);
        segEdge(m, {x0, h}, {x1, h}, {0, -1}, nx, s.edge, bw, s.dash, s.dashGap);
        segEdge(m, {x1, -h}, {x1, h}, {-1, 0}, ny, s.edge, bw, s.dash, s.dashGap);
        segEdge(m, {x0, -h}, {x0, h}, {1, 0}, ny, s.edge, bw, s.dash, s.dashGap);
    }
    if (s.rot != 0) {
        const float c = cosf(s.rot * PI / 180.0f), sn = sinf(s.rot * PI / 180.0f);
        for (MV &v : m.v) {
            float x = c * v.x - sn * v.y, y = sn * v.x + c * v.y;
            v.x = x, v.y = y;
        }
    }
    for (MV &v : m.v) v.z = LIFT;
    return m;
}

inline bool hasIcon(const ShapeSpec &s) { return s.icon[0] && s.iconAlpha > 0 && s.iconSize > 0; }

// 1.2: the circle an icon goes in, centred on (*cx, 0) before spec.rot: the largest the shape
// holds (a hole in the middle, or a line of sight cut, only hides part of it).
inline void iconCircle(const ShapeSpec &s, float *cx, float *r) {
    *cx = 0, *r = s.a;
    if (s.kind == RECT) {
        *cx = (s.a - s.b) / 2, *r = fminf(s.a + s.b, s.c) / 2;
    } else if (s.kind == CONE) {
        const float half = fminf(fmaxf(s.b, 1.0f), 360.0f) * 3.14159265359f / 360.0f;
        if (half < 1.5708f) *r = s.a * sinf(half) / (1 + sinf(half)), *cx = s.a - *r;
        else *cx = s.a / 2 * (3.14159265f - half) / 1.5708f, *r = s.a - *cx;
    }
}

constexpr float ICON_CROP = 0.43f; // of the texture, from its middle: 0.5 would show the icons' dark border

// 1.2: the icon over the finished flat mesh m of s: a round mesh of its own, rings around its
// centre no further apart than `step` (the ground samples' spacing), three at least in the fade.
// Its vertices and triangles go at the end of the fill's (draped, cut by the line of sight and by
// a merge as the fill), the shape's own are not touched. Left out when the indices do not hold both.
inline void addIcon(Mesh &m, const ShapeSpec &s, float step, const Outline *o) {
    const float TAU = 6.28318530718f;
    if (step <= 0) step = 1;
    float cx, big;
    iconCircle(s, &cx, &big);
    const float R = big * s.iconSize, fade = fminf(fmaxf(s.iconFade, 0.05f), R);
    const int in = clampi((int)ceilf((R - fade) / step - 1e-3f), R - fade > 0.01f ? 1 : 0, 64);
    const int out = clampi((int)ceilf(fade / step - 1e-3f), 3, 64);
    const int nr = in + out, na = clampi((int)ceilf(TAU * R / (1.15f * step)), 24, 128);
    auto radius = [&](int k) {
        return k <= in && in ? (R - fade) * (float)k / (float)in : R - fade + fade * (float)(k - in) / (float)out;
    };
    auto smooth = [](float t) { t = clamp01(t); return t * t * (3 - 2 * t); };
    // A vertex past the contour is brought back on it, straight towards the icon's centre: nothing
    // drawn outside, and no ground asked for there. With that centre itself past it (a line of
    // sight cut): its triangles are left out instead (their visible corners are faint).
    auto past = [&](float x, float y) {
        return contourDepth(s.kind, s.a, s.kind == CIRCLE ? 0 : s.b, s.kind == CONE ? 0 : s.c, o, x, y) < EDGE * 0.5f;
    };
    const bool lost = past(cx, 0);
    const float GONE = -1; // the u of a vertex left out
    auto pull = [&](float &x, float &y) {
        float lo = 0, hi = 1;
        for (int i = 0; i < 8; i++) {
            const float t = (lo + hi) / 2;
            (past(cx + (x - cx) * t, y * t) ? hi : lo) = t;
        }
        x = cx + (x - cx) * lo, y *= lo;
    };
    const float none = alphaU(0.5f / 255.0f);
    std::vector<MV> v; // the centre, then the rings
    v.reserve((size_t)(1 + nr * na));
    for (int k = 0; k <= nr; k++)
        for (int i = 0; i < (k ? na : 1); i++) {
            const float d = radius(k), a = TAU * (float)i / (float)na;
            float x = cx + cosf(a) * d, y = sinf(a) * d;
            const float inside = contourDepth(s.kind, s.a, s.b, s.c, o, x, y) - EDGE * 0.5f;
            const bool out_of = inside < 0 && past(x, y);
            if (out_of && !lost) pull(x, y);
            v.push_back(MV{x, y, 0.0f, alphaU(s.iconAlpha * smooth(fminf(inside, R - d) / fade)), ICON_V});
            if (out_of && lost) v.back().u = GONE;
        }
    std::vector<MV> nv;
    std::vector<uint16_t> nt;
    std::vector<int32_t> at(v.size(), -1);
    const size_t first = m.fillVerts;
    auto tri = [&](int a, int b, int c) {
        if (v[a].u < none && v[b].u < none && v[c].u < none) return; // nothing to see
        if (v[a].u < 0 || v[b].u < 0 || v[c].u < 0) return;          // GONE
        for (int q : {a, b, c}) {
            if (at[q] < 0) at[q] = (int32_t)(first + nv.size()), nv.push_back(v[q]);
            nt.push_back((uint16_t)at[q]);
        }
    };
    auto ring = [&](int k, int i) { return 1 + (k - 1) * na + i % na; };
    for (int i = 0; i < na; i++) tri(0, ring(1, i), ring(1, i + 1));
    for (int k = 1; k < nr; k++)
        for (int i = 0; i < na; i++) {
            tri(ring(k, i), ring(k + 1, i + 1), ring(k + 1, i));
            tri(ring(k, i), ring(k, i + 1), ring(k + 1, i + 1));
        }
    if (nt.empty() || m.v.size() + nv.size() > 65534) return;
    const float rot = s.rot * TAU / 360.0f, rc = cosf(rot), rs = sinf(rot);
    for (MV &p : nv) {
        const float x = rc * p.x - rs * p.y, y = rs * p.x + rc * p.y;
        p.x = x, p.y = y, p.z = LIFT;
    }
    const uint16_t n = (uint16_t)nv.size();
    for (uint16_t &q : m.t)
        if (q >= first) q = (uint16_t)(q + n);
    m.v.insert(m.v.begin() + (ptrdiff_t)first, nv.begin(), nv.end());
    m.t.insert(m.t.begin() + (ptrdiff_t)m.fillEnd, nt.begin(), nt.end());
    m.fillVerts += n, m.fillEnd += (uint32_t)nt.size();
    // The texture: its top (t = 0) along (ux, uy), its right edge to the right of it.
    const float turn = rot + s.iconTurn * TAU / 360.0f, ux = cosf(turn), uy = sinf(turn), k = ICON_CROP / R;
    const float mx = rc * cx, my = rs * cx;
    m.is[0] = k * uy, m.is[1] = -k * ux, m.is[2] = 0.5f - m.is[0] * mx - m.is[1] * my;
    m.it[0] = -k * ux, m.it[1] = -k * uy, m.it[2] = 0.5f - m.it[0] * mx - m.it[1] * my;
}

// The flat mesh (z = 0). step > 0: no sample spacing larger than step (for draping).
// 0.9.63: stripes that need more than the 65535 vertices a mesh may have are left out
// (the shape is drawn with a plain fill) rather than failing.
inline Mesh shapeMesh(const ShapeSpec &s, float step, const Outline *o = nullptr) {
    Mesh m = buildShape(s, step, hasStripes(s), o);
    if (m.full && hasStripes(s)) m = buildShape(s, step, false, o);
    if (hasIcon(s)) addIcon(m, s, step, o); // 1.2
    return m;
}

inline float liftOf(const ShapeSpec &s) { return s.lift > 0 ? s.lift : DRAPE_LIFT; }

// 1.1: a draped mesh's vertices more than zCut yards above or below the shape's point
// (their ground, before its lift) get alpha 0: the triangles stay, unseen. Returns
// how many.
inline int applyZCut(Mesh &m, float zCut) {
    if (zCut <= 0) return 0;
    int n = 0;
    const float zero = alphaU(0);
    for (MV &v : m.v)
        if (fabsf(v.z - m.lift) > zCut) v.u = zero, n++;
    return n;
}

// 0.9.59: a shape with `top` is drawn through walls (no depth test).
inline std::vector<uint8_t> onTop(std::vector<uint8_t> m, bool top) {
    if (top && !m.empty()) m2patch::orMaterialFlags(m.data(), m.size(), m2patch::NO_DEPTH_TEST);
    return m;
}

inline std::vector<uint8_t> filledModel(const ShapeSpec &s) {
    return onTop(meshModel(shapeMesh(s, 0), {s.r, s.g, s.bl, 1.0f}, FILL_TEXTURE_PATH), s.top);
}

// Ground heights on a square grid aligned to the world (cells at whole multiples of
// the step), filled outward from the shape's point: each sample casts a short
// vertical ray starting a little above its neighbour's height, so a ceiling or an
// upper floor is not taken for the ground and slopes are followed.
// ray(x, y, zTop, zBottom, &z) -> hit (world coordinates). Being world-aligned, a
// cell is probed at the same x, y whatever the shape's spot and facing, so a shape
// fitted again a little further (one attached to a moving unit) asks the same rays
// again for most of its cells: groundcache_core.h answers them.
// Positions given to at() are offsets from the shape's point, in world axes.
struct GroundGrid {
    float x0, y0, step; // offset of cell (0, 0) from the shape's point
    int nx, ny;
    std::vector<float> z;
    int rays = 0, misses = 0;
    float at(float lx, float ly) const {
        float fx = (lx - x0) / step, fy = (ly - y0) / step;
        int ix = clampi((int)floorf(fx), 0, nx - 2), iy = clampi((int)floorf(fy), 0, ny - 2);
        float tx = fminf(fmaxf(fx - (float)ix, 0.0f), 1.0f), ty = fminf(fmaxf(fy - (float)iy, 0.0f), 1.0f);
        const float *r0 = &z[iy * nx], *r1 = &z[(iy + 1) * nx];
        return (r0[ix] * (1 - tx) + r0[ix + 1] * tx) * (1 - ty) + (r1[ix] * (1 - tx) + r1[ix + 1] * tx) * ty;
    }
};

// m: the mesh already turned into world axes, around the shape's point (wx, wy, wz).
template <typename Ray>
inline GroundGrid sampleGround(const Mesh &m, float step, float wx, float wy, float wz, Ray &&ray) {
    float minx = 0, maxx = 0, miny = 0, maxy = 0;
    for (const MV &v : m.v) {
        minx = fminf(minx, v.x), maxx = fmaxf(maxx, v.x);
        miny = fminf(miny, v.y), maxy = fmaxf(maxy, v.y);
    }
    GroundGrid g;
    g.step = step;
    // World cell indices; double so far coordinates (+-17000) give the same cells.
    const double ds = step;
    int ix0 = (int)floor(((double)wx + minx) / ds), iy0 = (int)floor(((double)wy + miny) / ds);
    int ix1 = (int)ceil(((double)wx + maxx) / ds), iy1 = (int)ceil(((double)wy + maxy) / ds);
    g.nx = clampi(ix1 - ix0 + 1, 2, 4 * GRID_MAX);
    g.ny = clampi(iy1 - iy0 + 1, 2, 4 * GRID_MAX);
    g.x0 = (float)((double)ix0 * ds - wx);
    g.y0 = (float)((double)iy0 * ds - wy);
    g.z.assign(g.nx * g.ny, wz);
    std::vector<uint8_t> done(g.nx * g.ny, 0);
    const float up = 1.5f + 1.2f * step, down = 40.0f;
    // 0.9.60: a sample may differ from the neighbour it was probed from by at most
    // `jump` (steeper than 45 degrees, plus a yard): a bigger one is an edge (a wall
    // top, a crate, or a drop into a canal below the street), and the shape goes on
    // flat over it. Before, one such sample pulled its vertices yards up or down: a
    // thin curtain, hidden in the wall or the drop, visible with `onTop`.
    const float jump = 1.0f + 1.0f * step;
    auto probe = [&](int i, float ref, float above, bool first) {
        // Exactly the same floats for a cell every time (the cache keys on them).
        float x = (float)((double)(ix0 + i % g.nx) * ds), y = (float)((double)(iy0 + i / g.nx) * ds);
        float hz;
        g.rays++;
        // 0.9.64: a neighbour's ray stops `jump` below it. A hit further down was refused
        // anyway (an edge), so the answer is the same, and the ray is 6 yards long
        // instead of 43: each one costs less (fewer WMO groups crossed).
        if (ray(x, y, ref + above, ref - (first ? down : jump), &hz) &&
            (first || fabsf(hz - ref) <= jump)) // the first: ref is the z given, not a sample
            g.z[i] = hz;
        else
            g.z[i] = ref, g.misses++;
        done[i] = 1;
    };
    // 0.9.64: only the cells whose heights a vertex reads (at()'s four corners), and a
    // line of cells from the shape's point out to them so each probe still starts
    // from a neighbour's height. A ring without fill reads ~1/4 of its square.
    std::vector<uint8_t> need(g.nx * g.ny, 0);
    auto mark = [&](float lx, float ly) {
        float fx = (lx - g.x0) / step, fy = (ly - g.y0) / step;
        int ix = clampi((int)floorf(fx), 0, g.nx - 2), iy = clampi((int)floorf(fy), 0, g.ny - 2);
        need[iy * g.nx + ix] = need[iy * g.nx + ix + 1] = 1;
        need[(iy + 1) * g.nx + ix] = need[(iy + 1) * g.nx + ix + 1] = 1;
    };
    // 1.2: the icon's own cells wait for pass 3: the shape's are probed in the same
    // order as without an icon, so an icon never changes the outline (next to a wall or a
    // trunk, a cell's height depends on the neighbour it is reached from).
    bool icon = false;
    for (const MV &v : m.v)
        if (iconVertex(v)) icon = true;
        else mark(v.x, v.y);
    int sx = clampi((int)floorf(-g.x0 / step + 0.5f), 0, g.nx - 1), sy = clampi((int)floorf(-g.y0 / step + 0.5f), 0, g.ny - 1);
    // The line out to the first cell the vertices need, then the shape's point's own cells
    // (DrapeHeights::centre), joined to the line where it starts.
    std::vector<uint8_t> path(g.nx * g.ny, 0);
    for (int x = sx; x < g.nx && !need[sy * g.nx + x]; x++) path[sy * g.nx + x] = 1;
    mark(0, 0);
    int left = 0;
    for (int i = 0; i < g.nx * g.ny; i++) left += need[i], path[i] |= need[i];
    path[sy * g.nx + sx] = 1;
    std::vector<int> queue;
    queue.reserve(g.nx * g.ny);
    queue.push_back(sy * g.nx + sx);
    probe(queue[0], wz, 2.5f, true);
    left -= need[queue[0]];
    const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    // Outward from the probed cells. Pass 1 stays on the needed cells and the line;
    // pass 2 (needed cells not joined to the others, as dashes apart) goes through any
    // cell, and stops once every needed cell has its height. Pass 3: the same for the icon.
    for (int pass = 0; pass < (icon ? 3 : 2); pass++) {
        if (pass == 2) {
            for (const MV &v : m.v)
                if (iconVertex(v)) mark(v.x, v.y);
            left = 0;
            for (int i = 0; i < g.nx * g.ny; i++) left += need[i] && !done[i];
        }
        if (left <= 0) continue;
        if (pass >= 1) {
            queue.clear();
            for (int i = 0; i < g.nx * g.ny; i++)
                if (done[i]) queue.push_back(i);
        }
        for (size_t q = 0; q < queue.size() && left > 0; q++) {
            int i = queue[q], x = i % g.nx, y = i / g.nx;
            for (auto &d : nb) {
                int xx = x + d[0], yy = y + d[1], j = yy * g.nx + xx;
                if (xx < 0 || yy < 0 || xx >= g.nx || yy >= g.ny || done[j] || (pass == 0 && !path[j])) continue;
                probe(j, g.z[i], up, false);
                left -= need[j];
                queue.push_back(j);
            }
        }
    }
    return g;
}

// A shape draped over the ground around world point (wx, wy, wz): the model is
// placed at that point with facing 0; the facing is in the vertices.
// heights (optional): world z of the lowest and highest vertex and of the
// ground at the shape's point (before DRAPE_LIFT), for the log.
struct DrapeHeights {
    float lo, hi, centre;
};

// 0.9.64: in two parts. drapeMesh lays a flat mesh (shapeMesh(s, drapeStep(...)), which
// callers may keep and reuse) over the ground; drapedFile writes the model file.
// 1.1 (DP_GetModelStats().drapeVersion 2): the fill's vertices lie on the grid's heights
// (bilinear between samples `step` apart, 1-1.5 yards for a ring of 20-23); the edge
// bands' (v[fillVerts..], all of a shape without fill) are raised by the ground found
// above the grid's height under each: a ray of their own (edgeRay) at the nearest point of
// the EDGE_SNAP lattice, and as much as it is above the grid's height there. A bump
// between two samples no longer hides the edge (Molten Core's rocks, 11 Dec 2026); never
// lower than the grid's (a dip between samples keeps them as before). That ray keeps the
// grid's rules: from `up` above, down to `jump` below, a hit further away is an edge (a
// wall top, a drop): no raise. On flat ground and uniform slopes nothing changes (the same
// files as before). lift: above the ground. edges false: the grid's heights only (as
// before 1.1: a shape on the move, models.cpp).
template <typename Ray, typename EdgeRay>
inline Mesh drapeMeshEdges(Mesh m, float step, float wx, float wy, float wz, float facing, Ray &&ray,
                           EdgeRay &&edgeRay, int *rays = nullptr, int *misses = nullptr,
                           DrapeHeights *heights = nullptr, float lift = DRAPE_LIFT, int *edgeRays = nullptr,
                           bool edges = true) {
    const float c = cosf(facing), sn = sinf(facing);
    for (MV &v : m.v) {
        float x = c * v.x - sn * v.y, y = sn * v.x + c * v.y;
        v.x = x, v.y = y;
    }
    for (float *q : {m.is, m.it}) { // 1.2: the icon's texture turns with the mesh
        const float a = c * q[0] - sn * q[1], b = sn * q[0] + c * q[1];
        q[0] = a, q[1] = b;
    }
    GroundGrid g = sampleGround(m, step, wx, wy, wz, ray);
    const float up = 1.5f + 1.2f * step, jump = 1.0f + 1.0f * step; // as sampleGround
    float lo = 1e30f, hi = -1e30f;
    int ne = 0, nmiss = 0;
    for (size_t i = 0; i < m.v.size(); i++) {
        MV &v = m.v[i];
        float z = g.at(v.x, v.y);
        if (edges && i >= m.fillVerts) {
            // The lattice point nearest the vertex (world, double as the grid's cells), and
            // the grid's height there (the same for that point whatever the vertex).
            const double sx = floor(((double)wx + v.x) / EDGE_SNAP + 0.5) * EDGE_SNAP,
                         sy = floor(((double)wy + v.y) / EDGE_SNAP + 0.5) * EDGE_SNAP;
            const float ref = g.at((float)(sx - wx), (float)(sy - wy));
            float hz;
            ne++;
            if (edgeRay((float)sx, (float)sy, ref + up, ref - jump, &hz) && fabsf(hz - ref) <= jump)
                z += hz - ref > EDGE_RAISE_MIN ? hz - ref : 0.0f; // raised by the ground above the grid's
            else
                nmiss++;
        }
        v.z = z - wz + lift;
        lo = fminf(lo, wz + v.z), hi = fmaxf(hi, wz + v.z);
    }
    m.lift = lift;
    if (heights) *heights = DrapeHeights{lo, hi, g.at(0, 0)};
    if (rays) *rays = g.rays + ne;
    if (misses) *misses = g.misses + nmiss;
    if (edgeRays) *edgeRays = ne;
    return m;
}
// The same rays for the grid and the edges.
template <typename Ray>
inline Mesh drapeMesh(Mesh m, float step, float wx, float wy, float wz, float facing, Ray &&ray,
                      int *rays = nullptr, int *misses = nullptr, DrapeHeights *heights = nullptr,
                      float lift = DRAPE_LIFT) {
    return drapeMeshEdges(std::move(m), step, wx, wy, wz, facing, ray, ray, rays, misses, heights, lift);
}

inline std::vector<uint8_t> drapedFile(const ShapeSpec &s, const Mesh &draped) {
    const IconLayer icon = {s.icon, {s.iconR, s.iconG, s.iconB}, s.iconAdd}; // 1.2
    return onTop(meshModel(draped, {s.r, s.g, s.bl, 1.0f}, FILL_TEXTURE_PATH, nullptr, hasIcon(s) ? &icon : nullptr), s.top);
}

// 0.9.64: the vertex heights of a draped mesh, to 1/20 yard. Two fits of one spec with
// the same value lay the same mesh (whatever their facing: the vertices come in the same
// order, so the mesh of one turned by the facing difference is the other): a refit with
// an unchanged value keeps its file and entity.
inline uint64_t heightKey(const Mesh &m) {
    uint64_t h = 1469598103934665603ull;
    for (const MV &v : m.v) {
        int32_t q = (int32_t)floorf(v.z * 20.0f + 0.5f);
        h = (h ^ (uint32_t)q) * 1099511628211ull;
    }
    return h ^ (uint64_t)m.v.size() << 48;
}

template <typename Ray>
inline std::vector<uint8_t> drapedModel(const ShapeSpec &s, float wx, float wy, float wz, float facing, Ray &&ray,
                                        int *rays = nullptr, int *misses = nullptr, DrapeHeights *heights = nullptr) {
    float step = drapeStep(shapeExtent(s));
    return drapedFile(s, drapeMesh(shapeMesh(s, step), step, wx, wy, wz, facing, ray, rays, misses, heights, liftOf(s)));
}

// Linear alpha ramp: texel x has alpha x / (W - 1).
inline std::vector<uint8_t> fillTexture() {
    const uint32_t W = FILL_W, H = 4;
    Buf b;
    b.reserve(1172);
    memcpy(&b.d[0], "BLP2", 4);
    b.put<uint32_t>(4, 1);
    b.put<uint8_t>(8, 1);
    b.put<uint8_t>(9, 8);
    b.put<uint8_t>(10, 8);
    b.put<uint8_t>(11, 1);
    b.put<uint32_t>(12, W);
    b.put<uint32_t>(16, H);
    for (int i = 0; i < 256; i++) b.put<uint32_t>(148 + 4 * i, 0xFFFFFFFFu);
    uint32_t w = W, h = H;
    for (int level = 0; level < 16; level++) {
        uint32_t n = w * h;
        uint32_t o = b.reserve(n * 2);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                // Each mip texel covers W / w ramp texels: their mean alpha.
                float a = w > 1 ? (((float)x + 0.5f) * (float)(W / w) - 0.5f) / (float)(W - 1) : 0.5f;
                b.d[o + n + y * w + x] = (uint8_t)(fminf(fmaxf(a, 0.0f), 1.0f) * 255.0f + 0.5f);
            }
        b.put<uint32_t>(20 + 4 * level, o);
        b.put<uint32_t>(84 + 4 * level, n * 2);
        if (w == 1 && h == 1) break;
        if (w > 1) w /= 2;
        if (h > 1) h /= 2;
    }
    return b.d;
}

} // namespace ringmodel
