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
struct Mesh {
    std::vector<MV> v;
    std::vector<uint16_t> t;
    bool full = false; // something did not fit in the 16-bit indices and was left out
};

inline std::vector<uint8_t> meshModel(const Mesh &mesh, Rgba col, const char *texture);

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

inline std::vector<uint8_t> meshModel(const Mesh &mesh, Rgba col, const char *texture) {
    float r = 0.5f, zmin = -1.0f, zmax = 1.0f;
    for (const MV &p : mesh.v) {
        r = fmaxf(r, sqrtf(p.x * p.x + p.y * p.y));
        zmin = fminf(zmin, p.z);
        zmax = fmaxf(zmax, p.z);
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

    // One static bone at the origin (108 bytes).
    b.align(4);
    uint32_t bone = b.reserve(108);
    b.put<int32_t>(bone + 0, -1);    // key bone: none
    b.put<int16_t>(bone + 8, -1);    // parent: none
    for (int t = 0; t < 3; t++) b.put<int16_t>(bone + 12 + 28 * t + 2, -1);
    b.arr(0x34, 1, bone);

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
        b.put<float>(v + 28, 1.0f);               // normal z
        b.put<float>(v + 32, p.u);
        b.put<float>(v + 36, p.v);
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
    uint32_t sub = b.reserve(32);    // one submesh
    b.put<uint16_t>(sub + 6, (uint16_t)nv);
    b.put<uint16_t>(sub + 10, (uint16_t)nt);
    b.put<uint16_t>(sub + 12, 1);    // bone count
    b.put<uint16_t>(sub + 16, 1);    // bone influences
    b.arr(view + 24, 1, sub);
    uint32_t batch = b.reserve(24);  // one batch (texture unit)
    b.put<uint8_t>(batch + 0, 0x10); // static texture
    b.put<uint16_t>(batch + 8, 0);   // color 0
    b.put<uint16_t>(batch + 14, 1);  // texture count
    b.arr(view + 32, 1, batch);
    // view + 40: bone count max, 0 like the marker models

    // Colors: one, static.
    b.align(4);
    uint32_t colors = b.reserve(56);
    b.arr(0x54, 1, colors);
    Vec rgb = {col.r, col.g, col.b};
    staticTrack(b, colors, rgb);
    staticTrack(b, colors + 28, (int16_t)(col.a * 32767.0f));

    // Texture.
    b.align(4);
    uint32_t tex = b.reserve(16);
    size_t plen = strlen(texture) + 1;
    o = b.reserve((uint32_t)plen);
    memcpy(&b.d[o], texture, plen);
    b.arr(tex + 8, (uint32_t)plen, o);
    b.arr(0x5C, 1, tex);

    // Transparency: one, opaque.
    b.align(4);
    uint32_t transp = b.reserve(28);
    b.arr(0x64, 1, transp);
    staticTrack(b, transp, (int16_t)0x7FFF);

    o = b.add<int16_t>(-1);          // replaceable texture lookup
    b.arr(0x7C, 1, o);
    o = b.add<uint16_t>(0x17);       // material: unlit, unfogged, two-sided, no depth write
    b.add<uint16_t>(2);              //           alpha blend
    b.arr(0x84, 1, o);
    o = b.add<int16_t>(0);           // bone lookup
    b.arr(0x8C, 1, o);
    o = b.add<int16_t>(0);           // texture lookup
    b.arr(0x94, 1, o);
    o = b.add<int16_t>(0);           // texture unit lookup
    b.arr(0x9C, 1, o);
    o = b.add<int16_t>(0);           // transparency lookup
    b.arr(0xA4, 1, o);
    o = b.add<int16_t>(-1);          // UV animation lookup: none
    b.arr(0xAC, 1, o);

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
constexpr float DRAPE_LIFT = 0.2f;  // above the sampled ground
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
};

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

// Fill alpha at p (shape space, before rot): fill at the point, fillEnd at the far end.
inline float fillAt(const ShapeSpec &s, Pt p) {
    if (!hasFade(s)) return s.fill;
    float t = s.kind == RECT ? (s.a > 0 ? p.x / s.a : 0.0f) : (s.a > 0 ? sqrtf(p.x * p.x + p.y * p.y) / s.a : 0.0f);
    return s.fill + (s.fillEnd - s.fill) * clamp01(t);
}
// A stripe keeps its contrast with the fill around it as the fill fades.
inline float stripeAt(const ShapeSpec &s, Pt p) { return clamp01(fillAt(s, p) + s.stripeFill - s.fill); }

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
inline void addPiece(Mesh &m, const ShapeSpec &s, const StripeLines &st, const std::vector<Pt> &poly) {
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
    for (const Pt &p : poly) amax = fmaxf(amax, stripe ? stripeAt(s, p) : fillAt(s, p));
    if (amax < 0.5f / 255.0f) return; // nothing to see: no vertices spent
    uint32_t first = (uint32_t)m.v.size();
    if (first + poly.size() > 65535) {
        m.full = true;
        return;
    }
    for (const Pt &p : poly) m.v.push_back({p.x, p.y, 0.0f, alphaU(stripe ? stripeAt(s, p) : fillAt(s, p)), 0.5f});
    for (uint32_t i = 1; i + 1 < poly.size(); i++)
        for (uint32_t k : {0u, i, i + 1}) m.t.push_back((uint16_t)(first + k));
}

// The fill from rows of points (quads between them), with the fade and the stripes.
inline void addFill(Mesh &m, const ShapeSpec &s, const std::vector<std::vector<Pt>> &rows, bool stripes) {
    if (!stripes && !hasFade(s)) {
        addRows(m, rows, std::vector<float>(rows.size(), s.fill)); // as before 0.9.63
        return;
    }
    if (rows.size() < 2 || rows[0].size() < 2) return;
    const size_t n = rows[0].size();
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
                addPiece(m, s, st, clipSide(poly, st, b, true));
                poly = clipSide(poly, st, b, false);
            }
            addPiece(m, s, st, poly);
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

// The flat mesh (z = 0). step > 0: no sample spacing larger than step (for draping).
// stripes false: the fill without them (the fallback when they do not fit).
inline Mesh buildShape(const ShapeSpec &s, float step, bool stripes) {
    const float PI = 3.14159265359f;
    Mesh m;
    // 0.9.63: a fill to draw at all: the plain fill, its fade, or the stripes alone.
    const bool fill = s.fill > 0 || (hasFade(s) && s.fillEnd > 0) || (stripes && s.stripeFill > 0);
    auto pieces = [&](float len, int flat) { return step > 0 ? clampi((int)ceilf(len / step), flat, 256) : flat; };
    if (s.kind == CIRCLE || s.kind == CONE) {
        float ro = s.a, ri = s.kind == CIRCLE ? s.b : s.c;
        float span = s.kind == CONE ? fminf(fmaxf(s.b, 1.0f), 360.0f) * PI / 180.0f : 2 * PI;
        bool full = span >= 2 * PI - 1e-4f;
        float a0 = full ? 0.0f : -span / 2, a1 = full ? 2 * PI : span / 2;
        // The edge band fits in the shape: half the width each when there are two edges.
        const float bw = fminf(EDGE, (ro - ri) / (ri >= 0.05f ? 2.0f : 1.0f));
        // Flat: 128 around a full circle. Draped: one per sample step, at least 64 around.
        int seg = step > 0 ? clampi(std::max((int)ceilf(span * ro / step), (int)ceilf(64.0f * span / (2 * PI))), 8, 256)
                           : clampi((int)ceilf(128.0f * span / (2 * PI)), 8, 128);
        if (fill) {
            int nr = pieces(ro - ri, 1);
            std::vector<std::vector<Pt>> rows;
            for (int k = 0; k <= nr; k++) rows.push_back(arc(ri + (ro - ri) * (float)k / (float)nr, a0, a1, seg));
            addFill(m, s, rows, stripes);
        }
        arcEdge(m, ro, a0, a1, seg, true, s.edge, bw, s.dash, s.dashGap, full);
        if (ri >= 0.05f) arcEdge(m, ri, a0, a1, seg, false, s.edge, bw, s.dash, s.dashGap, full);
        if (!full) {
            int ns = pieces(ro - ri, 1);
            Pt d0 = {cosf(a0), sinf(a0)}, d1 = {cosf(a1), sinf(a1)};
            segEdge(m, {d0.x * ri, d0.y * ri}, {d0.x * ro, d0.y * ro}, {-d0.y, d0.x}, ns, s.edge, bw, s.dash, s.dashGap);
            segEdge(m, {d1.x * ri, d1.y * ri}, {d1.x * ro, d1.y * ro}, {d1.y, -d1.x}, ns, s.edge, bw, s.dash, s.dashGap);
        }
    } else {
        float x0 = -s.b, x1 = s.a, h = s.c / 2;
        int nx = pieces(x1 - x0, 1), ny = pieces(s.c, 1);
        const float bw = fminf(EDGE, fminf(s.c, x1 - x0) / 2);
        if (fill) {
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

// The flat mesh (z = 0). step > 0: no sample spacing larger than step (for draping).
// 0.9.63: stripes that need more than the 65535 vertices a mesh may have are left out
// (the shape is drawn with a plain fill) rather than failing.
inline Mesh shapeMesh(const ShapeSpec &s, float step) {
    if (hasStripes(s)) {
        Mesh m = buildShape(s, step, true);
        if (!m.full) return m;
    }
    return buildShape(s, step, false);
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
    for (const MV &v : m.v) mark(v.x, v.y);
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
    // cell, and stops once every needed cell has its height.
    for (int pass = 0; pass < 2 && left > 0; pass++) {
        if (pass == 1) {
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
template <typename Ray>
inline Mesh drapeMesh(Mesh m, float step, float wx, float wy, float wz, float facing, Ray &&ray,
                      int *rays = nullptr, int *misses = nullptr, DrapeHeights *heights = nullptr) {
    const float c = cosf(facing), sn = sinf(facing);
    for (MV &v : m.v) {
        float x = c * v.x - sn * v.y, y = sn * v.x + c * v.y;
        v.x = x, v.y = y;
    }
    GroundGrid g = sampleGround(m, step, wx, wy, wz, ray);
    float lo = 1e30f, hi = -1e30f;
    for (MV &v : m.v) {
        v.z = g.at(v.x, v.y) - wz + DRAPE_LIFT;
        lo = fminf(lo, wz + v.z), hi = fmaxf(hi, wz + v.z);
    }
    if (heights) *heights = DrapeHeights{lo, hi, g.at(0, 0)};
    if (rays) *rays = g.rays;
    if (misses) *misses = g.misses;
    return m;
}

inline std::vector<uint8_t> drapedFile(const ShapeSpec &s, const Mesh &draped) {
    return onTop(meshModel(draped, {s.r, s.g, s.bl, 1.0f}, FILL_TEXTURE_PATH), s.top);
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
    return drapedFile(s, drapeMesh(shapeMesh(s, step), step, wx, wy, wz, facing, ray, rays, misses, heights));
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
