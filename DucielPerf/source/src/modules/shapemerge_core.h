// 1.1: merged ground shapes (spec field `merge`), host-testable (tests/test_shapemerge.cpp).
//
// Shapes of one addon with the same merge group draw their union: each one leaves out
//   - its edge bands where they lie inside another shape of the group, so the group's
//     outline is the outer edges only (the union's outline: no line crosses a pack);
//   - its fill where it lies inside a shape of the group that comes first (lower model id),
//     so every spot of the union is filled once (no darker overlaps).
// Done on the draped mesh, after zCut: the triangles inside are dropped, those across the
// other shape's outline cut along it (bisection on the edges, 1/128 of the edge: under
// 0.02 yard), with new vertices shared between neighbouring triangles. The cut follows the
// other shape's exact outline (circle, cone, rect, or its line of sight radii), not the
// mesh's sample spacing: no saw teeth at the crossings.
//
// Each shape is tested as it is drawn now: its point, its shown facing plus rotation, its
// spec, its line of sight outline (shape space, as the fit that drew it). A spec with zCut
// only hides the parts of the others whose ground is within zCut of its point's height
// (where it draws itself).
#pragma once

#include <math.h>
#include <stdint.h>

#include <vector>

#include "ringmodel.h"

namespace shapemerge {

constexpr float TAU = 6.28318530718f;
constexpr int BISECT = 7; // crossing points to 1/128 of a triangle's edge
// 1.1 fadeIn (fadeFill): a fill side whose middle is drawn more than FADE_TOL off its true
// alpha is halved, up to FADE_PASSES times, not below FADE_MIN_SIDE yards (x + y).
constexpr float FADE_TOL = 0.02f;
constexpr int FADE_PASSES = 3;
constexpr float FADE_MIN_SIDE = 0.15f;

// Another shape of the group, as drawn now (world axes).
struct Other {
    float x, y, z;    // its point (z: the ground there, for zCut)
    float turn;       // radians: the world direction of its +x (shown facing + rotation)
    char kind;        // ringmodel::Kind
    float a, b, c;    // sizes, as ShapeSpec
    float half;       // cone: half the angle, radians
    float reach2;     // squared distance past which nothing is inside
    float zCut;       // 0: every height
    const ringmodel::Outline *outline; // line of sight radii (shape space), null: none
    bool over;        // comes first: our fill hides inside it too
};

// Farthest point of a shape from its own point.
inline float reach(const ringmodel::ShapeSpec &s) { return ringmodel::shapeExtent(s); }

inline Other other(const ringmodel::ShapeSpec &s, float x, float y, float z, float shownFacing,
                   const ringmodel::Outline *o, bool over) {
    Other r;
    r.x = x, r.y = y, r.z = z;
    r.turn = shownFacing + s.rot * 3.14159265359f / 180.0f;
    r.kind = s.kind;
    r.a = s.a, r.b = s.b, r.c = s.c;
    r.half = s.kind == ringmodel::CONE ? fminf(fmaxf(s.b, 1.0f), 360.0f) * 3.14159265359f / 360.0f : 3.2f;
    float re = reach(s);
    r.reach2 = re * re;
    r.zCut = s.zCut;
    r.outline = o && !o->empty() ? o : nullptr;
    r.over = over;
    return r;
}

// World point (wx, wy) with ground at wz inside the shape (its drawn area, not its hole).
inline bool inside(const Other &s, float wx, float wy, float wz) {
    const float dx = wx - s.x, dy = wy - s.y, d2 = dx * dx + dy * dy;
    if (d2 >= s.reach2) return false;
    if (s.zCut > 0 && fabsf(wz - s.z) > s.zCut) return false;
    if (s.kind == ringmodel::RECT) {
        const float c = cosf(s.turn), sn = sinf(s.turn);
        const float lx = c * dx + sn * dy, ly = -sn * dx + c * dy;
        return lx >= -s.b && lx <= s.a && fabsf(ly) <= s.c * 0.5f;
    }
    const float inner = s.kind == ringmodel::CIRCLE ? s.b : s.c;
    if (d2 < inner * inner) return false;
    if (s.kind == ringmodel::CIRCLE && !s.outline) return true;
    float ang = atan2f(dy, dx) - s.turn;
    if (s.kind == ringmodel::CONE && s.half < 3.14159f && fabsf(remainderf(ang, TAU)) > s.half) return false;
    if (!s.outline) return true;
    float r = s.outline->at(ang);
    if (r < 0) return true;
    r = fminf(fmaxf(r, inner), s.a);
    return d2 < r * r;
}

// 1.1 (fadeIn): how far world point (wx, wy) with ground at wz is inside the shape's contour
// (ringmodel::contourDepth), yards; very negative when outside its zCut heights or its reach.
inline float depth(const Other &s, float wx, float wy, float wz) {
    const float dx = wx - s.x, dy = wy - s.y;
    if (dx * dx + dy * dy >= s.reach2 || (s.zCut > 0 && fabsf(wz - s.z) > s.zCut)) return -1e30f;
    if (s.kind == ringmodel::CIRCLE && !s.outline) return ringmodel::contourDepth(s.kind, s.a, s.b, s.c, nullptr, dx, dy);
    const float c = cosf(s.turn), sn = sinf(s.turn);
    return ringmodel::contourDepth(s.kind, s.a, s.b, s.c, s.outline, c * dx + sn * dy, -sn * dx + c * dy);
}

struct Result {
    int hidden = 0; // triangles dropped (all inside)
    int cut = 0;    // triangles cut along an outline
    int added = 0;  // new vertices
    bool full = false; // out of 16-bit indices: the rest left uncut
    bool whole = false; // 1.1 (applySafe): the cut was not a safe file, the mesh left uncut
    uint64_t hash = 1469598103934665603ull; // what was cut, in shape space (see apply)
};

// Cuts mesh m (vertices around the shape's point, world axes with the fit's facing baked
// in) as drawn at (ox, oy, oz) turned by `delta` (the entity's facing): its fill's
// triangles (t[0, fillEnd)) out of the `over` shapes, its edges out of all of them.
// baked: the facing baked in the vertices; the hash is of the triangles kept and the new
// vertices turned back by it (shape space), so a mesh fitted again with another facing
// gives the same hash when it is the same shape turned (as ringmodel::heightKey).
inline Result apply(ringmodel::Mesh &m, float ox, float oy, float oz, float delta, float baked,
                    const std::vector<Other> &others) {
    Result res;
    if (others.empty() || m.t.empty()) return res;
    const float dc = cosf(delta), ds = sinf(delta);
    auto world = [&](float x, float y, float *wx, float *wy) {
        *wx = ox + dc * x - ds * y;
        *wy = oy + ds * x + dc * y;
    };
    // The ground under a vertex (its z less the mesh's lift), world.
    const float lift = m.lift;
    auto ground = [&](float z) { return oz + z - lift; };
    // Per vertex: inside the shapes that hide it: the fill's (v[0, fillVerts), not shared with
    // the edges) inside an `over` one, the edges' inside any. The first one found is enough;
    // the `over` ones are first in `all`, the nearest first in each list.
    // Buffers kept between calls (main thread only, as the models' tick): no allocation a cut.
    static std::vector<const Other *> over, all;
    static std::vector<uint16_t> f; // per vertex: 0 visible, else 1 + the index of a shape hiding it
    static std::vector<uint16_t> out;
    // The crossings made, by edge: open addressing, stamped by call (no clearing).
    struct Made {
        uint64_t key;
        uint32_t stamp;
        uint16_t idx;
    };
    static std::vector<Made> made;
    static uint32_t stamp;
    if (made.empty()) made.resize(1 << 13);
    if (++stamp == 0) {
        for (Made &x : made) x.stamp = 0;
        stamp = 1;
    }
    const size_t mask = made.size() - 1;
    size_t nmade = 0;
    over.clear(), all.clear(), out.clear();
    for (const Other &o : others)
        if (o.over) over.push_back(&o);
    all.assign(over.begin(), over.end());
    for (const Other &o : others)
        if (!o.over) all.push_back(&o);
    auto nearer = [&](const Other *a, const Other *b) {
        return (a->x - ox) * (a->x - ox) + (a->y - oy) * (a->y - oy) < (b->x - ox) * (b->x - ox) + (b->y - oy) * (b->y - oy);
    };
    std::sort(over.begin(), over.end(), nearer);
    std::sort(all.begin(), all.begin() + over.size(), nearer);
    std::sort(all.begin() + over.size(), all.end(), nearer);
    const size_t nv = m.v.size(), fv = m.fillVerts < nv ? m.fillVerts : nv;
    f.assign(nv, 0);
    const Other *last = nullptr; // neighbouring vertices are mostly inside the same shape
    for (size_t i = 0; i < nv; i++) {
        const std::vector<const Other *> &by = i < fv ? over : all;
        if (by.empty()) continue;
        float wx, wy;
        world(m.v[i].x, m.v[i].y, &wx, &wy);
        const float wz = ground(m.v[i].z);
        if (last && (i >= fv || last->over) && inside(*last, wx, wy, wz)) {
            f[i] = (uint16_t)(last - others.data() + 1);
            continue;
        }
        for (const Other *o : by)
            if (o != last && inside(*o, wx, wy, wz)) {
                f[i] = (uint16_t)(o - others.data() + 1), last = o;
                break;
            }
    }
    auto pred = [&](const ringmodel::MV &p, bool fill) {
        float wx, wy;
        world(p.x, p.y, &wx, &wy);
        const float wz = ground(p.z);
        for (const Other *o : fill ? over : all)
            if (inside(*o, wx, wy, wz)) return true;
        return false;
    };
    auto lerp = [](const ringmodel::MV &a, const ringmodel::MV &b, float t) {
        return ringmodel::MV{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                             a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t};
    };
    // The crossing on edge (in -> out), just on the outside; one vertex per edge.
    const float bc = cosf(-baked), bs = sinf(-baked);
    auto mix = [&](uint64_t x) { res.hash = (res.hash ^ x) * 1099511628211ull; };
    auto cross = [&](uint16_t in, uint16_t out, bool fill, uint16_t *idx) -> bool {
        uint64_t key = ((uint64_t)in << 17) | ((uint64_t)out << 1) | (fill ? 1u : 0u);
        size_t slot = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & mask;
        for (; made[slot].stamp == stamp; slot = (slot + 1) & mask)
            if (made[slot].key == key) return *idx = made[slot].idx, true;
        if (nmade * 2 >= made.size()) return res.full = true, false; // (never: 4096 crossings)
        if (m.v.size() >= 65535) return res.full = true, false;
        const ringmodel::MV a = m.v[in], b = m.v[out];
        // Where the edge leaves the shape hiding `in`; if another one still hides that point,
        // on to where it leaves them all.
        const Other &h = others[f[in] - 1];
        auto inH = [&](const ringmodel::MV &p) {
            float wx, wy;
            world(p.x, p.y, &wx, &wy);
            return inside(h, wx, wy, ground(p.z));
        };
        float lo = 0, hi = 1;
        for (int k = 0; k < BISECT; k++) {
            float mid = (lo + hi) * 0.5f;
            if (inH(lerp(a, b, mid))) lo = mid;
            else hi = mid;
        }
        if (pred(lerp(a, b, hi), fill))
            for (lo = hi, hi = 1; hi - lo > 1.0f / (float)(1 << BISECT);) {
                float mid = (lo + hi) * 0.5f;
                if (pred(lerp(a, b, mid), fill)) lo = mid;
                else hi = mid;
            }
        ringmodel::MV p = lerp(a, b, hi);
        *idx = (uint16_t)m.v.size();
        m.v.push_back(p);
        made[slot] = Made{key, stamp, *idx}, nmade++;
        res.added++;
        mix((uint32_t)(int32_t)floorf((bc * p.x - bs * p.y) * 20.0f + 0.5f));
        mix((uint32_t)(int32_t)floorf((bs * p.x + bc * p.y) * 20.0f + 0.5f));
        mix((uint32_t)(int32_t)floorf(p.u * 1024.0f + 0.5f));
        return true;
    };
    out.reserve(m.t.size() + 64);
    const size_t nt = m.t.size() / 3;
    uint32_t fillEnd = 0; // the fill's triangles stay first: where they end in `out`
    bool edges = false;
    for (size_t t = 0; t < nt; t++) {
        const uint16_t *q = &m.t[3 * t];
        const bool fill = 3 * t < m.fillEnd;
        if (!fill && !edges) edges = true, fillEnd = (uint32_t)out.size();
        const bool in[3] = {f[q[0]] != 0, f[q[1]] != 0, f[q[2]] != 0};
        const int n = in[0] + in[1] + in[2];
        if (n == 0 || res.full) {
            out.insert(out.end(), q, q + 3);
            continue;
        }
        mix(t + 1); // the triangle numbers touched, and how (with the new vertices)
        if (n == 3) {
            res.hidden++;
            mix(0xF00Du);
            continue;
        }
        // Turn the triangle (winding kept) so that the odd vertex is first.
        int k = 0;
        for (int i = 0; i < 3; i++)
            if (in[i] == (n == 1)) k = i;
        const uint16_t a = q[k], b = q[(k + 1) % 3], c = q[(k + 2) % 3];
        uint16_t ab, ac;
        if (n == 1) { // a inside: the quad b, c and the two crossings
            if (!cross(a, b, fill, &ab) || !cross(a, c, fill, &ac)) {
                out.insert(out.end(), q, q + 3);
                continue;
            }
            for (uint16_t x : {ab, b, c, ab, c, ac}) out.push_back(x);
            mix(1);
        } else { // a outside: the triangle a and the two crossings
            if (!cross(b, a, fill, &ab) || !cross(c, a, fill, &ac)) {
                out.insert(out.end(), q, q + 3);
                continue;
            }
            for (uint16_t x : {a, ab, ac}) out.push_back(x);
            mix(2);
        }
        res.cut++;
    }
    if (!edges) fillEnd = (uint32_t)out.size();
    if (out.empty()) { // 1.1: all inside the group: one triangle of no area (ringmodel::fileSafe)
        for (int i = 0; i < 3; i++) out.push_back(0);
        fillEnd = 0;
        mix(0xE3F7u);
    }
    m.t.assign(out.begin(), out.end());
    m.fillEnd = fillEnd;
    return res;
}

// 1.1 (spec.fadeIn, DP_GetModelStats().fadeVersion 1): after apply, the fill's alpha from the
// group's outline instead of the shape's own. At each fill vertex: the depth inside the union,
// taken as the largest depth inside the shapes of the group there (itself and the others,
// contourDepth), so fillEnd on the union's outline and fill from fadeIn yards inside it. That
// depth is one function over the whole group, the same on both sides of an outline hidden
// inside another shape (the fill there is cut along it, or not, by the order): no jump of the
// alpha at a hidden edge (the ghost arcs of a fade from each shape's point), and the band along
// a visible piece of edge is drawn by the shape that owns that piece (its colour) but where an
// older shape covers it, near the points where outlines cross (the fill's order: shapes that
// come first own the overlaps). Where that depth is not straight between a triangle's corners
// (its folds: where the shape it is deepest in changes, where the band ends), the triangle is
// cut finer, so the alpha drawn follows it (within FADE_TOL, 0.07 at the tip of the lens where
// two bands end). Where no shape's band is (deeper than fadeIn inside every shape there), the
// alpha is fill: the fill triangles with no alpha to see left there are dropped (always one
// triangle left, ringmodel::fileSafe). The alphas (to 1/1024) are in res.hash (a shape whose
// cut keeps its triangles but whose band changes, a newer shape moving in it, gets a new file).
// Vertices hidden by the spec's zCut keep alpha 0. o: the shape's own line of sight outline.
inline void fadeFill(ringmodel::Mesh &m, const ringmodel::ShapeSpec &s, const ringmodel::Outline *o, float ox,
                     float oy, float oz, float delta, float baked, const std::vector<Other> &others, Result &res) {
    // Per vertex (main thread only, as apply): its depth, the shape it is deepest in (-1 itself,
    // -2 hidden by zCut, -3 not a fill vertex), its alpha.
    static std::vector<float> dep, al, reachOf;
    static std::vector<int16_t> by;
    static std::vector<uint16_t> fill, next, keep;
    struct Made {
        uint32_t key, stamp; // stamp: this call's (no clearing of the table)
        uint16_t idx;
    };
    static std::vector<Made> made;
    static uint32_t stamp;
    const size_t fe = m.fillEnd < m.t.size() ? m.fillEnd : m.t.size();
    const float fin = s.fadeIn, dc = cosf(delta), ds = sinf(delta);
    const float turn = baked + s.rot * 3.14159265359f / 180.0f, lc = cosf(turn), ls = sinf(turn);
    const float bc = cosf(-baked), bs = sinf(-baked), lift = m.lift;
    auto mix = [&](uint64_t x) { res.hash = (res.hash ^ x) * 1099511628211ull; };
    // Depth of vertex p inside shape k (-1: itself).
    // The depth inside the union at p, and the shape giving it (stops at fadeIn: fill from there).
    // A shape's depth is at most its reach less the distance to its point (the disc of that
    // depth around p is inside it): the others that cannot go deeper are not measured.
    reachOf.resize(others.size());
    for (size_t j = 0; j < others.size(); j++) reachOf[j] = sqrtf(others[j].reach2);
    auto measure = [&](const ringmodel::MV &p, float *d, int16_t *k) {
        if (s.zCut > 0 && fabsf(p.z - lift) > s.zCut) return *d = 0, *k = -2, 0.0f; // applyZCut's alpha 0
        *d = ringmodel::contourDepth(s.kind, s.a, s.b, s.c, o, lc * p.x + ls * p.y, -ls * p.x + lc * p.y), *k = -1;
        const float wx = ox + dc * p.x - ds * p.y, wy = oy + dc * p.y + ds * p.x, wz = oz + p.z - lift;
        for (size_t j = 0; j < others.size() && *d < fin; j++) {
            const float dx = wx - others[j].x, dy = wy - others[j].y, r = reachOf[j] - *d;
            if (r <= 0 || dx * dx + dy * dy >= r * r) continue;
            const float x = depth(others[j], wx, wy, wz);
            if (x > *d) *d = x, *k = (int16_t)j;
        }
        return ringmodel::fadeAlpha(s, *d);
    };
    auto grow = [&](size_t n) { dep.resize(n, 0), al.resize(n, -1), by.resize(n, -3); };
    dep.assign(m.v.size(), 0), al.assign(m.v.size(), -1), by.assign(m.v.size(), -3);
    mix(0xFADEu);
    for (size_t k = 0; k < fe; k++) {
        const uint16_t i = m.t[k];
        if (by[i] == -3) al[i] = measure(m.v[i], &dep[i], &by[i]);
    }
    // Where the alpha is not straight between a triangle's corners (the fold where the shape it
    // is deepest in changes, along an outline hidden in a band; where the band ends, fadeIn deep,
    // when that is between two corners), the triangle is cut: a side whose middle is drawn more
    // than FADE_TOL off its true alpha is halved there, up to FADE_PASSES times. Decided by
    // side (the same for both triangles along it: no crack), one vertex per side.
    if (made.empty()) made.resize(1 << 13);
    if (++stamp == 0) {
        for (Made &x : made) x.stamp = 0;
        stamp = 1;
    }
    const size_t cap = made.size(), mask = cap - 1;
    size_t nmade = 0;
    auto half = [&](uint16_t a, uint16_t b) -> uint16_t { // 0xFFFF: not halved
        const uint32_t key = a < b ? (uint32_t)a << 16 | b : (uint32_t)b << 16 | a;
        size_t slot = (size_t)(key * 2654435761u >> 19) & mask;
        for (; made[slot].stamp == stamp; slot = (slot + 1) & mask)
            if (made[slot].key == key) return made[slot].idx;
        if (nmade * 2 >= cap) return 0xFFFF; // (never: 4096 sides)
        uint16_t idx = 0xFFFF;
        const ringmodel::MV &pa = m.v[a], &pb = m.v[b];
        // Both ends deepest in the same shape and on the same side of its band's end: straight
        // enough (as alone; the shape itself: its rows follow its own fade).
        const bool flat = by[a] == -2 || by[b] == -2 || (by[a] == by[b] && (by[a] == -1 || (dep[a] >= fin) == (dep[b] >= fin)));
        if (!flat && m.v.size() < 65535 && fabsf(pa.x - pb.x) + fabsf(pa.y - pb.y) > FADE_MIN_SIDE) {
            ringmodel::MV p{(pa.x + pb.x) * 0.5f, (pa.y + pb.y) * 0.5f, (pa.z + pb.z) * 0.5f, 0, (pa.v + pb.v) * 0.5f};
            float d;
            int16_t k;
            const float a2 = measure(p, &d, &k);
            if (fabsf(a2 - (al[a] + al[b]) * 0.5f) > FADE_TOL) {
                idx = (uint16_t)m.v.size();
                m.v.push_back(p);
                grow(m.v.size());
                al[idx] = a2, dep[idx] = d, by[idx] = k;
                mix((uint32_t)(int32_t)floorf((bc * p.x - bs * p.y) * 20.0f + 0.5f));
                mix((uint32_t)(int32_t)floorf((bs * p.x + bc * p.y) * 20.0f + 0.5f));
            }
        }
        made[slot] = Made{key, stamp, idx}, nmade++;
        return idx;
    };
    fill.assign(m.t.begin(), m.t.begin() + (ptrdiff_t)fe);
    for (int pass = 0; pass < FADE_PASSES; pass++) {
        next.clear();
        bool any = false;
        for (size_t k = 0; k + 2 < fill.size(); k += 3) {
            const uint16_t q[3] = {fill[k], fill[k + 1], fill[k + 2]};
            const uint16_t h[3] = {half(q[0], q[1]), half(q[1], q[2]), half(q[2], q[0])};
            const int n = (h[0] != 0xFFFF) + (h[1] != 0xFFFF) + (h[2] != 0xFFFF);
            if (n == 0) {
                next.insert(next.end(), q, q + 3);
                continue;
            }
            any = true;
            if (n == 3) {
                for (uint16_t x : {q[0], h[0], h[2], h[0], q[1], h[1], h[2], h[1], q[2], h[0], h[1], h[2]})
                    next.push_back(x);
                continue;
            }
            // Turned (winding kept) so that side 0 (q0 q1) is halved, and side 1 too when two.
            int r = 0;
            if (n == 1) r = h[0] != 0xFFFF ? 0 : h[1] != 0xFFFF ? 1 : 2;
            else r = h[2] == 0xFFFF ? 0 : h[0] == 0xFFFF ? 1 : 2;
            const uint16_t a = q[r], b = q[(r + 1) % 3], c = q[(r + 2) % 3], ab = h[r], bc2 = h[(r + 1) % 3];
            if (n == 1) {
                for (uint16_t x : {a, ab, c, ab, b, c}) next.push_back(x);
            } else {
                for (uint16_t x : {ab, b, bc2, a, ab, bc2, a, bc2, c}) next.push_back(x);
            }
        }
        fill.swap(next);
        if (!any) break;
    }
    // A triangle whose corners take their depth from different shapes can hold a dip of the
    // union no side shows (the tip of the lens where two bands end): its centre measured, a
    // fan of three when it is off (no side split, so no T-junction).
    for (size_t k = 0, nk = fill.size(); k + 2 < nk; k += 3) {
        const uint16_t a = fill[k], b = fill[k + 1], c = fill[k + 2];
        if ((by[a] == by[b] && by[b] == by[c]) || by[a] == -2 || by[b] == -2 || by[c] == -2 || m.v.size() >= 65535) continue;
        const ringmodel::MV &pa = m.v[a], &pb = m.v[b], &pc = m.v[c];
        ringmodel::MV p{(pa.x + pb.x + pc.x) / 3, (pa.y + pb.y + pc.y) / 3, (pa.z + pb.z + pc.z) / 3, 0, (pa.v + pb.v + pc.v) / 3};
        float d;
        int16_t kb;
        const float a2 = measure(p, &d, &kb);
        if (fabsf(a2 - (al[a] + al[b] + al[c]) / 3) <= FADE_TOL) continue;
        const uint16_t idx = (uint16_t)m.v.size();
        m.v.push_back(p);
        grow(m.v.size());
        al[idx] = a2, dep[idx] = d, by[idx] = kb;
        mix((uint32_t)(int32_t)floorf((bc * p.x - bs * p.y) * 20.0f + 0.5f));
        mix((uint32_t)(int32_t)floorf((bs * p.x + bc * p.y) * 20.0f + 0.5f));
        fill[k + 2] = idx;
        for (uint16_t x : {b, c, idx, c, a, idx}) fill.push_back(x);
    }
    for (size_t i = 0; i < m.v.size(); i++) {
        if (by[i] == -3) continue;
        // Written as hashed (1/1024): the same hash, the same file.
        const uint32_t q = (uint32_t)floorf(al[i] * 1024.0f + 0.5f);
        al[i] = (float)q / 1024.0f;
        m.v[i].u = ringmodel::alphaU(al[i]);
        mix((uint64_t)i << 16 | q);
    }
    // The fill's triangles with nothing to see dropped (the edges' kept, after them).
    const float none = 0.5f / 255.0f;
    keep.clear();
    for (size_t k = 0; k + 2 < fill.size(); k += 3)
        if (al[fill[k]] >= none || al[fill[k + 1]] >= none || al[fill[k + 2]] >= none)
            keep.insert(keep.end(), &fill[k], &fill[k] + 3);
    const uint32_t fillEnd = (uint32_t)keep.size();
    keep.insert(keep.end(), m.t.begin() + (ptrdiff_t)fe, m.t.end());
    if (keep.empty()) keep.assign(3, 0); // nothing left to see: one triangle of no area (fileSafe)
    m.t.assign(keep.begin(), keep.end());
    m.fillEnd = fillEnd;
}

// 1.1: apply, then the cut mesh checked (ringmodel::fileSafe); when it is not safe to
// draw, m is put back to `uncut` (the shape drawn whole, as without merge) and the result
// says so (whole, the hash of no cut). uncut: m before the call. A failed cut never makes a file the
// game cannot draw. spec (1.1, with fadeIn): its fill's alpha from the group's outline
// (fadeFill), o its line of sight outline.
inline Result applySafe(ringmodel::Mesh &m, const ringmodel::Mesh &uncut, float ox, float oy, float oz,
                        float delta, float baked, const std::vector<Other> &others,
                        const ringmodel::ShapeSpec *spec = nullptr, const ringmodel::Outline *o = nullptr) {
    Result res = apply(m, ox, oy, oz, delta, baked, others);
    if (spec && ringmodel::hasFadeIn(*spec) && !others.empty() && !res.full) {
        // 1.2: an icon keeps its own alpha: its triangles out of the fill for the fade, then back.
        std::vector<uint16_t> icon;
        if (ringmodel::hasIcon(*spec)) {
            size_t n = 0;
            for (size_t i = 0; i + 2 < m.fillEnd; i += 3)
                if (ringmodel::iconVertex(m.v[m.t[i]])) icon.insert(icon.end(), &m.t[i], &m.t[i] + 3);
                else std::copy(&m.t[i], &m.t[i] + 3, &m.t[n]), n += 3;
            m.t.erase(m.t.begin() + (ptrdiff_t)n, m.t.begin() + (ptrdiff_t)m.fillEnd);
            m.fillEnd = (uint32_t)n;
        }
        fadeFill(m, *spec, o && !o->empty() ? o : nullptr, ox, oy, oz, delta, baked, others, res);
        m.t.insert(m.t.begin() + (ptrdiff_t)m.fillEnd, icon.begin(), icon.end());
        m.fillEnd += (uint32_t)icon.size();
    }
    if (ringmodel::fileSafe(m) || !ringmodel::fileSafe(uncut)) return res;
    m.v.assign(uncut.v.begin(), uncut.v.end());
    m.t.assign(uncut.t.begin(), uncut.t.end());
    m.full = uncut.full, m.fillEnd = uncut.fillEnd, m.fillVerts = uncut.fillVerts;
    Result whole;
    whole.whole = true;
    return whole;
}

// dst = src, reusing dst's buffers (a merged shape's mesh before the cut, kept and copied
// for each cut).
inline void copyMesh(ringmodel::Mesh &dst, const ringmodel::Mesh &src) {
    dst.v.assign(src.v.begin(), src.v.end());
    dst.t.assign(src.t.begin(), src.t.end());
    dst.full = src.full, dst.fillEnd = src.fillEnd, dst.fillVerts = src.fillVerts, dst.lift = src.lift;
    for (int i = 0; i < 3; i++) dst.is[i] = src.is[i], dst.it[i] = src.it[i];
}

// Do two shapes' areas maybe meet (bounding circles)?
inline bool meets(float ax, float ay, float ra, float bx, float by, float rb) {
    const float dx = ax - bx, dy = ay - by, r = ra + rb;
    return dx * dx + dy * dy < r * r;
}

// Do two shapes merge: the same non-zero group, from the same addon.
inline bool merges(uint32_t groupA, int addonA, uint32_t groupB, int addonB) {
    return groupA != 0 && groupA == groupB && addonA == addonB;
}

// The group a spec's `merge` value names (a string, or a number as Lua writes it):
// FNV-1a, never 0.
inline uint32_t groupOf(const char *name) {
    uint32_t h = 2166136261u;
    for (const char *p = name; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    return h ? h : 1;
}

} // namespace shapemerge
