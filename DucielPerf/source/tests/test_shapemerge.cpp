// Merged ground shapes (1.1, spec field `merge`): src/modules/shapemerge_core.h on the real
// meshes of ringmodel.h, checked by where they draw (point in triangle over a grid), plus a
// bench (`test_shapemerge bench`): 40 circles of 8-20 yards in a dense pack, some moving,
// with and without merge, the per-frame work of models.cpp's tick redone with the same
// functions (fits, cuts, files, the group's bookkeeping of shapemerge_group.h). gsim: the
// same tick on fake models, to replay orders and timings of arrivals, moves and changes.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "../src/modules/fitsched_core.h"
#include "../src/modules/groundcache_core.h"
#include "../src/modules/shapemerge_core.h"
#include "../src/modules/shapemerge_group.h"
#include "../src/modules/shapepath_core.h"

static int g_fail;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
            g_fail++;                                                  \
        }                                                              \
    } while (0)

using ringmodel::Mesh;
using ringmodel::Outline;
using ringmodel::ShapeSpec;

static const float PI = 3.14159265359f;

static ShapeSpec circle(float r, uint32_t group = 7) {
    ShapeSpec s{};
    s.kind = ringmodel::CIRCLE;
    s.a = r;
    s.r = 1, s.g = 0.2f, s.bl = 0.1f, s.fill = 0.25f, s.edge = 0.9f, s.fillEnd = -1;
    s.merge = group;
    shapepath::normalizeSpec(s);
    return s;
}

static ShapeSpec cone(float r, float angle, uint32_t group = 7) {
    ShapeSpec s = circle(r, group);
    s.kind = ringmodel::CONE;
    s.b = angle;
    shapepath::normalizeSpec(s);
    return s;
}

// A shape of a test: its spec, point, facing, line of sight outline (shape space), ground z.
struct Shape {
    ShapeSpec s;
    float x, y, facing;
    Outline o;
    float z = 0;
};

static Mesh draped(const Shape &sh) {
    const float step = ringmodel::drapeStep(ringmodel::shapeExtent(sh.s));
    const float gz = sh.z;
    auto ray = [gz](float, float, float, float, float *z) {
        *z = gz;
        return true;
    };
    return ringmodel::drapeMesh(ringmodel::shapeMesh(sh.s, step, sh.o.empty() ? nullptr : &sh.o), step, sh.x, sh.y,
                                sh.z, sh.facing, ray);
}

static shapemerge::Other otherOf(const Shape &sh, bool over) {
    return shapemerge::other(sh.s, sh.x, sh.y, sh.z, sh.facing, sh.o.empty() ? nullptr : &sh.o, over);
}

// Every shape cut against the others of its group (the earlier ones come first), as
// models.cpp does (othersOf: the same group, bounding circles that meet).
static std::vector<Mesh> mergeAll(const std::vector<Shape> &v, std::vector<shapemerge::Result> *res = nullptr) {
    std::vector<Mesh> out;
    for (size_t i = 0; i < v.size(); i++) {
        Mesh m = draped(v[i]);
        std::vector<shapemerge::Other> others;
        for (size_t j = 0; j < v.size(); j++)
            if (j != i && shapemerge::merges(v[i].s.merge, 0, v[j].s.merge, 0) &&
                shapemerge::meets(v[i].x, v[i].y, shapemerge::reach(v[i].s), v[j].x, v[j].y, shapemerge::reach(v[j].s)))
                others.push_back(otherOf(v[j], j < i));
        const Mesh uncut = m;
        shapemerge::Result r = shapemerge::applySafe(m, uncut, v[i].x, v[i].y, v[i].z, 0.0f, v[i].facing, others,
                                                     &v[i].s, v[i].o.empty() ? nullptr : &v[i].o);
        if (res) res->push_back(r);
        out.push_back(m);
    }
    return out;
}

static bool inTri(float px, float py, const ringmodel::MV &a, const ringmodel::MV &b, const ringmodel::MV &c) {
    // A degenerate triangle (the fill's centre row: two corners at the point) covers nothing.
    if (fabsf((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) < 1e-7f) return false;
    float d1 = (px - b.x) * (a.y - b.y) - (a.x - b.x) * (py - b.y);
    float d2 = (px - c.x) * (b.y - c.y) - (b.x - c.x) * (py - c.y);
    float d3 = (px - a.x) * (c.y - a.y) - (c.x - a.x) * (py - a.y);
    bool neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
    return !(neg && pos);
}

// Does the mesh (drawn at x, y) cover the world point with its fill (or its edges)?
static bool covers(const Mesh &m, float x, float y, float px, float py, bool fill) {
    size_t from = fill ? 0 : m.fillEnd, to = fill ? m.fillEnd : m.t.size();
    for (size_t k = from; k + 2 < to; k += 3) {
        const ringmodel::MV &a = m.v[m.t[k]], &b = m.v[m.t[k + 1]], &c = m.v[m.t[k + 2]];
        if (inTri(px - x, py - y, a, b, c)) return true;
    }
    return false;
}

static bool insideShape(const Shape &sh, float px, float py) { return shapemerge::inside(otherOf(sh, false), px, py, sh.z); }

// Inside or outside of every shape the same at the point and 0.12 yard around it.
static bool clearOfOutlines(const std::vector<Shape> &v, float px, float py) {
    const float d = 0.12f;
    for (const Shape &sh : v) {
        bool in = insideShape(sh, px, py);
        for (int k = 0; k < 8; k++) {
            float a = (float)k * PI / 4;
            if (insideShape(sh, px + d * cosf(a), py + d * sinf(a)) != in) return false;
        }
    }
    return true;
}

struct Coverage {
    int points = 0, fillWrong = 0, edgeInside = 0;
};

// Over a grid: each point of the union filled exactly once, none outside; no edge inside
// another shape.
static Coverage checkUnion(const std::vector<Shape> &v, const std::vector<Mesh> &m, float x0, float y0, float x1,
                           float y1, float step = 0.37f) {
    Coverage c;
    // Off the mesh's own lines (a grid on the diagonal runs along its 45 degree spokes).
    for (float py = y0 + 0.0131f; py <= y1; py += step)
        for (float px = x0 + 0.0297f; px <= x1; px += step) {
            if (!clearOfOutlines(v, px, py)) continue;
            c.points++;
            int want = 0, fills = 0;
            for (size_t i = 0; i < v.size(); i++) {
                want |= insideShape(v[i], px, py);
                fills += covers(m[i], v[i].x, v[i].y, px, py, true);
                if (covers(m[i], v[i].x, v[i].y, px, py, false))
                    for (size_t j = 0; j < v.size(); j++)
                        if (j != i && insideShape(v[j], px, py)) {
                            c.edgeInside++;
                            break;
                        }
            }
            if (fills != want) {
                if (getenv("SM_DEBUG") && c.fillWrong < 6) printf("  wrong at %.2f %.2f: want %d fills %d\n", px, py, want, fills);
                c.fillWrong++;
            }
        }
    return c;
}

// Each circle's rim, 0.2 yard in, where no other shape is: drawn by its edge.
static int rimMissing(const std::vector<Shape> &v, const std::vector<Mesh> &m, size_t i, int n = 360) {
    int missing = 0;
    for (int k = 0; k < n; k++) {
        float a = 2 * PI * (float)k / (float)n, r = v[i].s.a - 0.2f;
        float px = v[i].x + r * cosf(a), py = v[i].y + r * sinf(a);
        if (!insideShape(v[i], px, py) || !clearOfOutlines(v, px, py)) continue;
        bool elsewhere = false;
        for (size_t j = 0; j < v.size(); j++) elsewhere |= j != i && insideShape(v[j], px, py);
        if (!elsewhere && !covers(m[i], v[i].x, v[i].y, px, py, false)) missing++;
    }
    return missing;
}

// Rim points of circle i inside another shape: drawn by no edge (none crosses the union).
static int rimInsideDrawn(const std::vector<Shape> &v, const std::vector<Mesh> &m, size_t i, int n = 360) {
    int drawn = 0;
    for (int k = 0; k < n; k++) {
        float a = 2 * PI * (float)k / (float)n, r = v[i].s.a - 0.2f;
        float px = v[i].x + r * cosf(a), py = v[i].y + r * sinf(a);
        if (!clearOfOutlines(v, px, py)) continue;
        bool elsewhere = false;
        for (size_t j = 0; j < v.size(); j++) elsewhere |= j != i && insideShape(v[j], px, py);
        if (elsewhere && covers(m[i], v[i].x, v[i].y, px, py, false)) drawn++;
    }
    return drawn;
}

static void testInside() {
    Shape c{circle(10), 0, 0, 0, {}};
    CHECK(insideShape(c, 9.9f, 0));
    CHECK(!insideShape(c, 10.1f, 0));
    ShapeSpec donut = circle(10);
    donut.b = 4;
    Shape d{donut, 0, 0, 0, {}};
    CHECK(!insideShape(d, 2, 0));
    CHECK(insideShape(d, 5, 0));
    Shape k{cone(10, 90), 0, 0, PI / 2, {}}; // pointing along +y
    CHECK(insideShape(k, 0, 5));
    CHECK(!insideShape(k, 5, 0));
    CHECK(insideShape(k, 3, 5));  // 31 degrees off the axis
    CHECK(!insideShape(k, 5, 3)); // 59 degrees off
    ShapeSpec rect = circle(1);
    rect.kind = ringmodel::RECT, rect.a = 10, rect.b = 2, rect.c = 4;
    Shape r{rect, 0, 0, 0, {}};
    CHECK(insideShape(r, 9, 1.9f));
    CHECK(!insideShape(r, 9, 2.1f));
    CHECK(insideShape(r, -1.9f, 0));
    CHECK(!insideShape(r, -2.1f, 0));
    // zCut: only around its point's height.
    ShapeSpec zc = circle(10);
    zc.zCut = 3;
    shapemerge::Other o = shapemerge::other(zc, 0, 0, 0, 0, nullptr, false);
    CHECK(shapemerge::inside(o, 1, 1, 2.9f));
    CHECK(!shapemerge::inside(o, 1, 1, 3.1f));
    CHECK(!shapemerge::inside(o, 1, 1, -3.1f));
    // Groups.
    CHECK(shapemerge::merges(5, 1, 5, 1));
    CHECK(!shapemerge::merges(5, 1, 6, 1));
    CHECK(!shapemerge::merges(5, 1, 5, 2)); // another addon
    CHECK(!shapemerge::merges(0, 1, 0, 1)); // no group
    CHECK(shapemerge::groupOf("pack") == shapemerge::groupOf("pack"));
    CHECK(shapemerge::groupOf("pack") != shapemerge::groupOf("pack2"));
    CHECK(shapemerge::groupOf("") != 0);
}

static void testTwoCircles() {
    std::vector<Shape> v = {{circle(10), 0, 0, 0, {}}, {circle(8), 12, 3, 0, {}}};
    std::vector<shapemerge::Result> res;
    std::vector<Mesh> m = mergeAll(v, &res);
    Coverage c = checkUnion(v, m, -11, -11, 21, 12);
    printf("two circles: %d points, fill wrong %d, edge inside %d; cut %d+%d triangles, hidden %d+%d, %d+%d new "
           "vertices\n",
           c.points, c.fillWrong, c.edgeInside, res[0].cut, res[1].cut, res[0].hidden, res[1].hidden, res[0].added,
           res[1].added);
    CHECK(c.points > 3000);
    CHECK(c.fillWrong == 0);
    CHECK(c.edgeInside == 0);
    CHECK(rimMissing(v, m, 0) == 0 && rimMissing(v, m, 1) == 0);
    CHECK(rimInsideDrawn(v, m, 0) == 0 && rimInsideDrawn(v, m, 1) == 0);
    CHECK(res[0].cut > 0 && res[1].cut > 0 && res[1].hidden > 0);
    // The crossing points of the two rims: the outline goes on through them, from one
    // shape's edge to the other's (an edge 0.1 yard on each side of it).
    // Rims: x^2 + y^2 = 100 and (x - 12)^2 + (y - 3)^2 = 64.
    float d = hypotf(12, 3), a = (100 - 64 + d * d) / (2 * d), h = sqrtf(100 - a * a);
    float ux = 12 / d, uy = 3 / d;
    for (float sgn : {1.0f, -1.0f}) {
        float cx = a * ux - sgn * h * uy, cy = a * uy + sgn * h * ux;
        // Just outside circle 1 along circle 0's rim, and just outside circle 0 along circle 1's.
        float a0 = atan2f(cy, cx), a1 = atan2f(cy - 3, cx - 12);
        bool on0 = false, on1 = false;
        for (float da : {0.02f, -0.02f}) {
            float px = 9.8f * cosf(a0 + da), py = 9.8f * sinf(a0 + da);
            if (!insideShape(v[1], px, py)) on0 |= covers(m[0], 0, 0, px, py, false);
            float qx = 12 + 7.8f * cosf(a1 + da), qy = 3 + 7.8f * sinf(a1 + da);
            if (!insideShape(v[0], qx, qy)) on1 |= covers(m[1], 12, 3, qx, qy, false);
        }
        CHECK(on0 && on1);
    }
}

static void testThreeCircles() {
    std::vector<Shape> v = {{circle(10), 0, 0, 0, {}}, {circle(9), 11, 2, 0, {}}, {circle(12), 5, 12, 0, {}}};
    std::vector<Mesh> m = mergeAll(v);
    Coverage c = checkUnion(v, m, -11, -11, 21, 25);
    printf("three circles: %d points, fill wrong %d, edge inside %d\n", c.points, c.fillWrong, c.edgeInside);
    CHECK(c.points > 5000);
    CHECK(c.fillWrong == 0);
    CHECK(c.edgeInside == 0);
    for (size_t i = 0; i < 3; i++) CHECK(rimMissing(v, m, i) == 0 && rimInsideDrawn(v, m, i) == 0);
}

static void testConeAndCircle() {
    std::vector<Shape> v = {{cone(15, 90), 0, 0, 0.3f, {}}, {circle(6), 12, 4, 0, {}}};
    std::vector<Mesh> m = mergeAll(v);
    Coverage c = checkUnion(v, m, -2, -10, 19, 15);
    printf("cone and circle: %d points, fill wrong %d, edge inside %d\n", c.points, c.fillWrong, c.edgeInside);
    CHECK(c.points > 2000);
    CHECK(c.fillWrong == 0);
    CHECK(c.edgeInside == 0);
    CHECK(rimMissing(v, m, 1) == 0 && rimInsideDrawn(v, m, 1) == 0);
    // The other order (the circle first): the same union.
    std::vector<Shape> w = {v[1], v[0]};
    std::vector<Mesh> n = mergeAll(w);
    Coverage d = checkUnion(w, n, -2, -10, 19, 15);
    CHECK(d.fillWrong == 0 && d.edgeInside == 0);
}

// A circle cut by a wall at x = 5 (line of sight radii) and a circle across the wall: the
// second one's edge stays where the first one is not drawn (behind the wall).
static void testLineOfSight() {
    Shape b{circle(12), 0, 0, 0, {}};
    b.o.full = 12;
    for (int j = 0; j < 48; j++) {
        float a = 2 * PI * (float)j / 48.0f, c = cosf(a);
        b.o.a.push_back(a), b.o.r.push_back(c > 0.01f ? fminf(12.0f, 5.0f / c) : 12.0f);
    }
    std::vector<Shape> v = {b, {circle(8), 12, 0, 0, {}}};
    std::vector<Mesh> m = mergeAll(v);
    Coverage c = checkUnion(v, m, -13, -13, 21, 13);
    printf("line of sight: %d points, fill wrong %d, edge inside %d\n", c.points, c.fillWrong, c.edgeInside);
    CHECK(c.points > 3000);
    CHECK(c.fillWrong == 0);
    CHECK(c.edgeInside == 0);
    CHECK(rimMissing(v, m, 1) == 0 && rimInsideDrawn(v, m, 1) == 0);
    // Circle 1's rim at x = 4.2 (inside the cut circle): no edge; at (8, 6.7) (inside the
    // full circle, behind the wall): its edge.
    CHECK(!covers(m[1], 12, 0, 4.2f, 0, false));
    CHECK(covers(m[1], 12, 0, 12 + 7.8f * cosf(2 * PI / 3), 7.8f * sinf(2 * PI / 3), false));
    // Without the outline the same point is inside circle 0: hidden.
    std::vector<Shape> w = {{circle(12), 0, 0, 0, {}}, v[1]};
    std::vector<Mesh> n = mergeAll(w);
    CHECK(!covers(n[1], 12, 0, 12 + 7.8f * cosf(2 * PI / 3), 7.8f * sinf(2 * PI / 3), false));
}

static void testZCut() {
    ShapeSpec low = circle(10);
    low.zCut = 3;
    Shape a{circle(8), 6, 0, 0, {}};
    a.z = 10; // a floor above
    std::vector<Shape> v = {{low, 0, 0, 0, {}}, a};
    std::vector<shapemerge::Result> res;
    mergeAll(v, &res);
    CHECK(res[1].hidden == 0 && res[1].cut == 0);
    v[0].s.zCut = 0; // without zCut it draws at every height: a's edges are cut
    res.clear();
    mergeAll(v, &res);
    CHECK(res[1].hidden > 0);
}

static void testAloneAndGroups() {
    // A group of one: nothing cut, the mesh as without merge.
    Shape s{circle(10), 3, 4, 0, {}};
    Mesh m0 = draped(s);
    std::vector<Mesh> m = mergeAll({s});
    CHECK(m[0].v.size() == m0.v.size() && m[0].t == m0.t && m[0].fillEnd == m0.fillEnd);
    // Two groups: not merged.
    std::vector<Shape> v = {{circle(10, 1), 0, 0, 0, {}}, {circle(8, 2), 12, 3, 0, {}}};
    std::vector<shapemerge::Result> res;
    std::vector<Mesh> n = mergeAll(v, &res);
    CHECK(res[0].cut == 0 && res[0].hidden == 0 && res[1].cut == 0 && res[1].hidden == 0);
    CHECK(n[1].t == draped(v[1]).t);
    // No group: not merged either.
    v[0].s.merge = v[1].s.merge = 0;
    res.clear();
    mergeAll(v, &res);
    CHECK(res[0].cut == 0 && res[1].cut == 0);
    // `merge` changes neither the path nor the file of a shape.
    ShapeSpec a = circle(10, 0), b = circle(10, 42);
    char pa[128], pb[128];
    shapepath::shapePath(pa, sizeof pa, a);
    shapepath::shapePath(pb, sizeof pb, b);
    CHECK(strcmp(pa, pb) == 0);
    CHECK(ringmodel::filledModel(a) == ringmodel::filledModel(b));
    Shape sa{a, 0, 0, 0, {}}, sb{b, 0, 0, 0, {}};
    CHECK(ringmodel::drapedFile(a, draped(sa)) == ringmodel::drapedFile(b, draped(sb)));
}

// The hash: the same mesh and the same others give the same one (a refit that finds the
// same cut keeps its file); another spot of the other shape, another one.
static void testHash() {
    Shape a{circle(10), 0, 0, 1.0f, {}}, b{circle(8), 12, 3, 0, {}};
    Mesh m1 = draped(a), m2 = draped(a);
    shapemerge::Result r1 = shapemerge::apply(m1, 0, 0, 0, 0, 1.0f, {otherOf(b, true)});
    shapemerge::Result r2 = shapemerge::apply(m2, 0, 0, 0, 0, 1.0f, {otherOf(b, true)});
    CHECK(r1.hash == r2.hash);
    CHECK(r1.hash != shapemerge::Result{}.hash);
    b.x += 1;
    Mesh m3 = draped(a);
    shapemerge::Result r3 = shapemerge::apply(m3, 0, 0, 0, 0, 1.0f, {otherOf(b, true)});
    CHECK(r3.hash != r1.hash);
    // Far away: nothing cut, the hash of no cut.
    b.x = 40;
    Mesh m4 = draped(a);
    shapemerge::Result r4 = shapemerge::apply(m4, 0, 0, 0, 0, 1.0f, {otherOf(b, true)});
    CHECK(r4.cut == 0 && r4.hidden == 0 && r4.hash == shapemerge::Result{}.hash);
}

// Drawn turned by delta (the entity's facing between two fits): the cut follows the world.
static void testDelta() {
    Shape a{cone(12, 120), 0, 0, 0, {}}, b{circle(6), 0, 9, 0, {}};
    Mesh m = draped(a); // baked facing 0, drawn turned by 90 degrees: points along +y
    std::vector<Shape> v = {Shape{cone(12, 120), 0, 0, PI / 2, {}}, b};
    shapemerge::apply(m, 0, 0, 0, PI / 2, 0.0f, {otherOf(b, false)});
    // Turn the vertices as the entity does, then check the drawn edges.
    for (ringmodel::MV &p : m.v) {
        float x = -p.y, y = p.x;
        p.x = x, p.y = y;
    }
    Mesh mb = draped(b); // and b cut by the cone as drawn (turned), which comes first
    shapemerge::apply(mb, 0, 9, 0, 0, 0, {otherOf(v[0], true)});
    Coverage c = checkUnion(v, {m, mb}, -12, -12, 12, 16, 0.5f);
    CHECK(c.points > 1000);
    CHECK(c.fillWrong == 0);
    CHECK(c.edgeInside == 0);
}

// --- Bench -------------------------------------------------------------------------------

static double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

struct BShape {
    ShapeSpec s;
    int id;
    float x, y, vx, vy;
    bool mover, fitted = false;
    float fx = 0, fy = 0;
    double next = 0;
    uint64_t key = 0;
    bool wasDirty = false; // (its group slot's dirty, last seen)
    double dirtySince = 0;
};

static float hills(float x, float y) { return 2.0f * sinf(x / 7.0f) + 1.5f * cosf(y / 9.0f); }

// The bench's shapes as their group sees them (shapemerge_group.h, as models.cpp's seenOf).
static std::vector<BShape> *g_bench;
static bool g_benchHilly;
static shapemerge::Seen benchSeen(int i) {
    const BShape &b = (*g_bench)[(size_t)i];
    shapemerge::Seen s;
    s.id = b.id, s.group = b.s.merge, s.addon = 0, s.map = 1;
    s.x = b.x, s.y = b.y, s.z = g_benchHilly ? hills(b.x, b.y) : 0.0f;
    s.turn = 0, s.spec = &b.s, s.fitted = b.fitted;
    return s;
}

struct BenchResult {
    double avg = 0, p99 = 0, max = 0, steadyMax = 0;
    long refits = 0, recuts = 0, recutsSame = 0, files = 0;
    double refitMs = 0, recutMs = 0, cutMs = 0;
    std::vector<double> lag; // ms from a shape's first mark to its cut
};

static BenchResult runBench(bool merge, int movers, float speed, bool hilly, unsigned seed, int recutCap = 2,
                            int frames = 1800, bool noFill = false, bool stopGo = false, bool haloed = false) {
    srand(seed);
    auto rnd = [] { return (float)rand() / (float)RAND_MAX; };
    std::vector<BShape> v(40);
    for (int i = 0; i < 40; i++) {
        BShape &b = v[i];
        b.s = circle(8 + 12 * rnd(), merge ? 9 : 0);
        if (noFill) b.s.fill = 0, shapepath::normalizeSpec(b.s);
        if (haloed) b.s.fill = 0, b.s.fillEnd = 0.5f, b.s.fadeIn = 2, shapepath::normalizeSpec(b.s); // 1.1
        b.id = i + 1;
        b.x = 30 * rnd(), b.y = 30 * rnd(); // a dense pack: 40 mobs in 30 x 30 yards
        b.mover = i < movers;
        float a = 2 * PI * rnd();
        b.vx = speed * cosf(a), b.vy = speed * sinf(a);
    }
    // The flat meshes, as models.cpp's flatMesh cache keeps them.
    g_bench = &v, g_benchHilly = hilly;
    shapemerge::Group group(40, &benchSeen);
    const Outline noOutline;
    Mesh uncut;
    std::vector<Mesh> flat(40);
    for (int i = 0; i < 40; i++) flat[i] = ringmodel::shapeMesh(v[i].s, ringmodel::drapeStep(v[i].s.a));
    auto ray = [hilly](float x, float y, float, float, float *z) {
        *z = hilly ? hills(x, y) : 0.0f;
        return true;
    };
    std::vector<std::vector<uint8_t>> kept(64); // files "kept" (copied as keep() does), reused ring
    size_t keptAt = 0;
    BenchResult r;
    std::vector<double> times;
    std::vector<shapemerge::Other> others;
    Mesh work;
    const double dt = 1000.0 / 60.0;
    auto gather = [&](const BShape &a, float x, float y) { group.others(a.id - 1, x, y, others); };
    auto store = [&](const ShapeSpec &s, const Mesh &m) {
        std::vector<uint8_t> bytes = ringmodel::drapedFile(s, m);
        kept[keptAt++ % kept.size()].assign(bytes.begin(), bytes.end());
        r.files++;
    };
    double now = 0;
    auto seenDirty = [&] { // when each shape was marked (the lag)
        for (BShape &b : v) {
            const bool d = group.s[(size_t)(b.id - 1)].dirty;
            if (d && !b.wasDirty) b.dirtySince = now;
            b.wasDirty = d;
        }
    };
    if (merge)
        for (int i = 0; i < 40; i++) group.join(i);
    for (int f = 0; f < frames; f++) {
        now = f * dt;
        const bool walking = !stopGo || fmod(now, 4000.0) < 2000.0;
        for (BShape &b : v)
            if (b.mover && walking) {
                b.x += b.vx * (float)(dt / 1000.0), b.y += b.vy * (float)(dt / 1000.0);
                if (b.x < 0 || b.x > 30) b.vx = -b.vx;
                if (b.y < 0 || b.y > 30) b.vy = -b.vy;
            }
        const double t0 = nowMs();
        struct Want {
            BShape *b;
            bool cut;
        };
        std::vector<Want> want;
        if (merge) group.frame((uint32_t)now, 1), seenDirty();
        for (BShape &b : v) {
            float dx = b.x - b.fx, dy = b.y - b.fy;
            if (now >= b.next && (!b.fitted || dx * dx + dy * dy >= 1.0f)) want.push_back({&b, false});
        }
        std::stable_sort(want.begin(), want.end(), [](const Want &a, const Want &b) { return a.b->next < b.b->next; });
        int refits = 0, created = 0;
        // A cut alone (models.cpp's recut): after the fits, their own queue (shapemerge_group.h).
        auto cutAlone = [&](BShape &b) {
            const double c0 = nowMs();
            shapemerge::Group::Slot &st = group.s[(size_t)(b.id - 1)];
            st.dirty = false, b.wasDirty = false;
            if (f >= 120) r.lag.push_back(now - b.dirtySince);
            shapemerge::copyMesh(work, st.mesh);
            gather(b, b.x, b.y);
            const float bz = hilly ? hills(b.x, b.y) : 0.0f;
            shapemerge::Result c = shapemerge::apply(work, b.x, b.y, bz, 0, 0, others);
            if (haloed && !others.empty()) shapemerge::fadeFill(work, b.s, nullptr, b.x, b.y, bz, 0, 0, others, c);
            uint64_t key = st.base ^ c.hash * 0xC2B2AE3D27D4EB4Full;
            group.cutMade(b.id - 1);
            if (key != b.key) store(b.s, work), b.key = key, created++, r.recuts++;
            else r.recutsSame++;
            r.recutMs += nowMs() - c0;
        };
        for (const Want &w : want) {
            if (refits >= 4 || created >= 4 || nowMs() - t0 >= 3.0) break;
            BShape &b = *w.b;
            const double f0 = nowMs();
            const float step = ringmodel::drapeStep(b.s.a), bz = hilly ? hills(b.x, b.y) : 0.0f;
            Mesh m = ringmodel::drapeMesh(flat[b.id - 1], step, b.x, b.y, bz, 0, ray);
            uint64_t key = ringmodel::heightKey(m);
            const uint64_t base = key;
            if (merge) {
                const double c0 = nowMs();
                shapemerge::copyMesh(uncut, m);
                gather(b, b.x, b.y);
                shapemerge::Result c = shapemerge::apply(m, b.x, b.y, bz, 0, 0, others);
                if (haloed && !others.empty()) shapemerge::fadeFill(m, b.s, nullptr, b.x, b.y, bz, 0, 0, others, c);
                key ^= c.hash * 0xC2B2AE3D27D4EB4Full;
                r.cutMs += nowMs() - c0;
            }
            if (!b.fitted || key != b.key) store(b.s, m), created++;
            b.key = key, b.fitted = true, b.fx = b.x, b.fy = b.y, b.next = now + 100;
            refits++, r.refits++;
            if (merge) {
                if (group.s[(size_t)(b.id - 1)].dirty && f >= 120) r.lag.push_back(now - b.dirtySince);
                group.fitted(b.id - 1, &uncut, &noOutline, base);
                b.wasDirty = false;
            }
            r.refitMs += nowMs() - f0;
        }
        if (merge) // the cuts alone: the first always, the others within the budgets
            for (int cuts = 0; cuts < recutCap; cuts++) {
                if (cuts && (refits + cuts >= 4 || created >= 4 || nowMs() - t0 >= 3.0)) break;
                const int i = group.nextCut((uint32_t)now, 1);
                if (i < 0) break;
                cutAlone(v[(size_t)i]);
            }
        if (merge) seenDirty();
        times.push_back(nowMs() - t0);
    }
    std::vector<double> s = times;
    std::sort(s.begin(), s.end());
    for (double t : times) r.avg += t;
    r.avg /= (double)times.size();
    r.p99 = s[(size_t)(0.99 * (double)(s.size() - 1))];
    r.max = s.back();
    for (size_t i = 120; i < times.size(); i++) r.steadyMax = std::max(r.steadyMax, times[i]); // after 2 s
    return r;
}

static void bench(int cap) {
    printf("bench: 40 circles of 8-20 yards in 30 x 30 yards, 60 fps for 30 s, caps as models.cpp (4 fits, 4 files, "
           "%d cuts alone a frame), ms per frame of fit work\n", cap);
    struct Case {
        const char *name;
        int movers;
        float speed;
        bool hilly, noFill, stopGo, haloed;
    } cases[] = {{"still, hills", 0, 0, true, false, false},
                 {"8 walking (2.5 yd/s), hills", 8, 2.5f, true, false, false},
                 {"8 walking (2.5 yd/s), flat", 8, 2.5f, false, false, false},
                 {"8 running (7 yd/s), hills", 8, 7.0f, true, false, false},
                 {"20 running (7 yd/s), hills", 20, 7.0f, true, false, false},
                 {"8 walk 2 s, stop 2 s, hills", 8, 2.5f, true, false, true},
                 {"8 walking, rings no fill", 8, 2.5f, true, true, false},
                 {"8 walk/stop, rings no fill", 8, 2.5f, true, true, true},
                 {"8 walking, halos (fadeIn 2)", 8, 2.5f, true, false, false, true},
                 {"8 walk/stop, halos", 8, 2.5f, true, false, true, true},
                 {"20 running, halos", 20, 7.0f, true, false, false, true}};
    for (const Case &c : cases) {
        BenchResult a{}, b{};
        const int runs = 3;
        for (int k = 0; k < runs; k++) {
            BenchResult x = runBench(false, c.movers, c.speed, c.hilly, 11 + k, cap, 1800, c.noFill, c.stopGo, c.haloed);
            BenchResult y = runBench(true, c.movers, c.speed, c.hilly, 11 + k, cap, 1800, c.noFill, c.stopGo, c.haloed);
            b.lag.insert(b.lag.end(), y.lag.begin(), y.lag.end());
            a.avg += x.avg / runs, a.p99 += x.p99 / runs, a.max = std::max(a.max, x.max),
                a.steadyMax = std::max(a.steadyMax, x.steadyMax);
            b.avg += y.avg / runs, b.p99 += y.p99 / runs, b.max = std::max(b.max, y.max),
                b.steadyMax = std::max(b.steadyMax, y.steadyMax);
            a.refits += x.refits, a.files += x.files, a.refitMs += x.refitMs;
            b.refits += y.refits, b.files += y.files, b.refitMs += y.refitMs, b.recuts += y.recuts,
                b.recutsSame += y.recutsSame, b.recutMs += y.recutMs, b.cutMs += y.cutMs;
        }
        const double secs = 30.0 * runs;
        printf("  %-28s without: %.3f ms/frame avg, p99 %.3f, max after 2 s %.3f; %.1f fits/s, %.1f files/s, %.3f ms/fit\n",
               c.name, a.avg, a.p99, a.steadyMax, a.refits / secs, a.files / secs, a.refits ? a.refitMs / a.refits : 0);
        printf("  %-28s with:    %.3f ms/frame avg, p99 %.3f, max after 2 s %.3f; %.1f fits/s, %.1f files/s, %.3f ms/fit "
               "(cut %.3f), %.1f cuts alone/s (+%.1f same), %.3f ms/cut alone\n",
               "", b.avg, b.p99, b.steadyMax, b.refits / secs, b.files / secs, b.refits ? b.refitMs / b.refits : 0,
               b.refits ? b.cutMs / b.refits : 0, b.recuts / secs, b.recutsSame / secs,
               (b.recuts + b.recutsSame) ? b.recutMs / (b.recuts + b.recutsSame) : 0);
        std::sort(b.lag.begin(), b.lag.end());
        double lagAvg = 0;
        for (double x : b.lag) lagAvg += x;
        lagAvg = b.lag.empty() ? 0 : lagAvg / (double)b.lag.size();
        printf("  %-28s extra:   %+.3f ms/frame avg, %+.3f p99, %+.3f max after 2 s; %+.1f files/s; a cut %.0f ms late "
               "on average, p95 %.0f ms\n",
               "", b.avg - a.avg, b.p99 - a.p99, b.steadyMax - a.steadyMax, (b.files - a.files) / secs, lagAvg,
               b.lag.empty() ? 0.0 : b.lag[(size_t)(0.95 * (double)(b.lag.size() - 1))]);
    }
}

// --- The group's bookkeeping (shapemerge_group.h, models.cpp's g_group) on fake models ----
// gsim: models.cpp's tick for attached ground shapes (fits with the same keys and files,
// cuts alone, the queue with its caps, fits cut short by the ray budget), on flat ground or
// hills, so the order and timing of arrivals, moves and changes can be replayed.
namespace gsim {
struct Model {
    int id = 0;
    ShapeSpec spec{};
    bool fitted = false, force = false, follow = false;
    float ux = 0, uy = 0, uturn = 0;                  // the unit
    float x = 0, y = 0, z = 0;                        // drawn at (its ground point)
    float facing = 0, drapeFacing = 0, fitFacing = 0; // the entity's; baked in the fit; asked
    float ax = 0, ay = 0, az = 0;                     // where it was fitted
    uint64_t key = 0;
    uint32_t next = 0;
    int file = -1; // the file drawn (-1: flat)
    // g_costed: where and since when its unit stands, the fit in use laid its edges, fits cut
    // short in a row (models.cpp's still_at, still_since, fit_edges, pend).
    float sx = 0, sy = 0;
    uint32_t stillSince = 0;
    bool edges = false;
    int pend = 0;
};
constexpr int N = 48;
constexpr uint64_t MIX = 0xC2B2AE3D27D4EB4Full;
static Model g_m[N];
static bool g_hills;
static int g_pendingOdds; // one fit in n cut short by the ray budget (0: none)
// 11 Dec, mergeVersion 2: the update's budget spent before its fits (unitPosition, entities,
// the group's frame: ~3 ms in Molten Core), a shape whose fits are always cut short by the
// ray budget (-1: none), and the queue before (cuts alone among the fits) to show the stall.
static bool g_budgetSpent, g_oldQueue;
static int g_stuckFit = -1;
// 11 Dec, drapeVersion 3 (fitsched_core.h): the frame's time simulated (g_costed): the work
// before the fits (g_preMs to g_preMs2 ms, uniform), RAY_MS a ground ray cast (the cache
// missed), FIT_MS a fit's own work (mesh, cut, file) and a cut alone's; the rays answered by
// caches as models.cpp's (g_ground, g_edge_ground), within the ray budget (GROUND_RAY_MS
// from the fits' start); the edges laid as models.cpp's (ringmodel::drapeMeshEdges). And
// the fits before that fix (g_oldFits): the update's budget from its start, the shapes
// waiting longest first, a first fit with its edges.
static bool g_costed, g_oldFits;
static double g_preMs, g_preMs2, g_clock, g_rayDeadline, g_frameMax, g_frameSum, g_fitsMax;
static bool g_refused;
static groundcache::Cache g_rays, g_edgeRays;
constexpr double RAY_MS = 0.010, FIT_MS = 0.2;
static long g_raysCast, g_frames;
static uint32_t g_now;
static int g_nextId;
static long g_recuts, g_same, g_fits;
static std::vector<Mesh> g_files;
static std::vector<std::string> g_fileKeys;

static float groundAt(float x, float y) { return g_hills ? hills(x, y) : 0.0f; }
static shapemerge::Seen seen(int i) {
    const Model &m = g_m[i];
    shapemerge::Seen s;
    s.id = m.id, s.group = m.spec.merge, s.addon = 0, s.map = 1;
    s.x = m.x, s.y = m.y, s.z = m.z;
    s.turn = m.facing + (m.fitted ? m.drapeFacing : 0.0f);
    s.spec = &m.spec, s.fitted = m.fitted;
    return s;
}
static shapemerge::Group g_group(N, &seen);
static const Outline g_noOutline;

static void reset(bool hills = false, int pendingOdds = 0) {
    for (Model &m : g_m) m = Model{};
    g_group = shapemerge::Group(N, &seen);
    g_files.clear(), g_fileKeys.clear();
    g_hills = hills, g_pendingOdds = pendingOdds;
    g_budgetSpent = g_oldQueue = false, g_stuckFit = -1;
    g_costed = g_oldFits = false, g_preMs = g_preMs2 = g_clock = g_rayDeadline = 0;
    g_frameMax = g_frameSum = g_fitsMax = 0, g_raysCast = g_frames = 0;
    g_rays = groundcache::Cache{}, g_edgeRays = groundcache::Cache{};
    g_now = 1000, g_nextId = 1, g_recuts = g_same = g_fits = 0;
}
static int slotOf(const Model &m) { return (int)(&m - g_m); }

// storeFile: the same key (lookup) finds the same file.
static int store(const std::string &key, const Mesh &mesh, bool lookup) {
    if (lookup)
        for (size_t i = 0; i < g_fileKeys.size(); i++)
            if (g_fileKeys[i] == key) return (int)i;
    g_files.push_back(mesh), g_fileKeys.push_back(key);
    return (int)g_files.size() - 1;
}

// refit + fitShape. False: cut short (rays spent), nothing changed.
static bool fit(Model &m, float px, float py, float pz, float want) {
    if (g_pendingOdds && rand() % g_pendingOdds == 0) return false;
    if (&m - g_m == g_stuckFit) return false;
    const float step = ringmodel::drapeStep(ringmodel::shapeExtent(m.spec));
    auto ray = [](float x, float y, float, float, float *z) {
        *z = groundAt(x, y);
        return true;
    };
    Mesh mesh;
    bool edges = false;
    if (g_costed) { // models.cpp's fitShape: cached rays within the frame's ray budget
        const bool still = (int32_t)(g_now - m.stillSince) >= 250;
        edges = g_oldFits ? !m.fitted || still : fitsched::edges(true, m.fitted, still);
        g_clock += FIT_MS;
        g_refused = false;
        auto cast = [](float x, float y, float, float, float *z) {
            *z = groundAt(x, y);
            g_clock += RAY_MS, g_raysCast++;
            return true;
        };
        auto grid = [&](float x, float y, float top, float bottom, float *z) {
            return g_rays.ray(x, y, top, bottom, z, g_now, cast, g_clock < g_rayDeadline, &g_refused);
        };
        auto edge = [&](float x, float y, float top, float bottom, float *z) {
            return g_edgeRays.ray(x, y, top, bottom, z, g_now, cast, g_clock < g_rayDeadline, &g_refused);
        };
        mesh = ringmodel::drapeMeshEdges(ringmodel::shapeMesh(m.spec, step), step, px, py, pz, want, grid, edge,
                                         nullptr, nullptr, nullptr, ringmodel::DRAPE_LIFT, nullptr, edges);
        if (g_refused) return false; // rays spent: next frame, those cast from the caches
    } else {
        mesh = ringmodel::drapeMesh(ringmodel::shapeMesh(m.spec, step), step, px, py, pz, want, ray);
    }
    ringmodel::applyZCut(mesh, m.spec.zCut);
    uint64_t key = ringmodel::heightKey(mesh);
    const uint64_t base = key;
    char kstr[200];
    shapepath::shapePath(kstr, sizeof kstr, m.spec);
    size_t kl = strlen(kstr);
    snprintf(kstr + kl, sizeof kstr - kl, "@%.1f,%.1f,%.1f,%.2f%s", (double)px, (double)py, (double)pz, (double)want,
             g_costed && !edges ? "~" : "");
    const bool merged = m.spec.merge != 0;
    Mesh uncut;
    if (merged) {
        uncut = mesh;
        std::vector<shapemerge::Other> others;
        g_group.others(slotOf(m), px, py, others);
        shapemerge::Result c = shapemerge::applySafe(mesh, uncut, px, py, pz, 0.0f, want, others, &m.spec);
        key ^= c.hash * MIX;
        kl = strlen(kstr);
        snprintf(kstr + kl, sizeof kstr - kl, "|M%016llX", (unsigned long long)key);
    }
    const uint64_t same = m.fitted && !m.force ? m.key : 0;
    const bool isSame = same && key == same;
    m.next = g_now + 150;
    if (!isSame) m.file = store(kstr, mesh, merged), m.drapeFacing = want, m.key = key, m.fitted = true;
    m.ax = px, m.ay = py, m.az = pz, m.fitFacing = want, m.force = false, m.edges = edges;
    g_fits++;
    if (merged) {
        m.facing = want - m.drapeFacing;
        g_group.fitted(slotOf(m), isSame ? nullptr : &uncut, &g_noOutline, base);
    }
    return true;
}

// recut. True when it drew a new file.
static bool recut(Model &m) {
    shapemerge::Group::Slot &st = g_group.s[slotOf(m)];
    st.dirty = false;
    if (g_costed) g_clock += FIT_MS;
    if (g_oldQueue) m.next = g_now + 150;
    if (!m.fitted) return false;
    if (st.mesh.v.empty()) return m.force = true, false;
    Mesh mesh = st.mesh;
    std::vector<shapemerge::Other> others;
    g_group.others(slotOf(m), m.x, m.y, others);
    shapemerge::Result c =
        shapemerge::applySafe(mesh, st.mesh, m.x, m.y, m.z, m.facing, m.drapeFacing, others, &m.spec);
    const uint64_t key = st.base ^ c.hash * MIX;
    g_group.cutMade(slotOf(m));
    if (key == m.key) return g_same++, false;
    char kstr[200];
    shapepath::shapePath(kstr, sizeof kstr, m.spec);
    size_t kl = strlen(kstr);
    snprintf(kstr + kl, sizeof kstr - kl, "@%.1f,%.1f,%.1f,%.2f#0.0,0.0|M%016llX", (double)m.ax, (double)m.ay,
             (double)m.az, (double)m.drapeFacing, (unsigned long long)key);
    m.file = store(kstr, mesh, true), m.key = key;
    g_recuts++;
    return true;
}

static void tick() {
    g_now += 16;
    struct Want {
        Model *m;
        float x, y, z, want;
        bool cut;
    };
    std::vector<Want> w;
    // The update's work before its fits: none, or (g_budgetSpent) all its budget.
    g_clock = g_costed ? g_preMs + (g_preMs2 - g_preMs) * (double)rand() / (double)RAND_MAX : g_budgetSpent ? 3.5 : 0.0;
    for (Model &m : g_m) {
        if (!m.id) continue;
        const float px = m.ux, py = m.uy, pz = groundAt(px, py);
        const float want = m.follow ? m.uturn : m.drapeFacing;
        const float dx = px - m.ax, dy = py - m.ay;
        if (fabsf(px - m.sx) >= 0.1f || fabsf(py - m.sy) >= 0.1f) m.sx = px, m.sy = py, m.stillSince = g_now;
        const bool edgesDue = g_costed && m.fitted && !m.edges && (int32_t)(g_now - m.stillSince) >= 250;
        if ((int32_t)(g_now - m.next) >= 0 &&
            (!m.fitted || m.force || dx * dx + dy * dy >= 1.0f || fabsf(pz - m.az) >= 1.0f ||
             fabsf(remainderf(want - m.fitFacing, 2 * PI)) >= 8.0f * PI / 180.0f || edgesDue))
            w.push_back({&m, px, py, pz, want, false});
        m.facing = want - (m.fitted ? m.drapeFacing : 0.0f);
        m.x = px, m.y = py, m.z = pz;
    }
    if (!g_group.list.empty()) {
        g_group.frame(g_now, 1);
        if (g_oldQueue)
            for (int i : g_group.list) {
                Model &m = g_m[i];
                if (!g_group.s[i].dirty || !m.fitted || (int32_t)(g_now - m.next) < 0) continue;
                bool queued = false;
                for (const Want &x : w) queued |= x.m == &m;
                if (!queued) w.push_back({&m, m.x, m.y, m.z, 0.0f, true});
            }
    }
    // models.cpp: fitsched's order and budget; before drapeVersion 3 (g_oldFits, and with the
    // old queue) the shapes waiting longest first, within the update's budget from its start.
    const bool oldFits = g_oldFits || g_oldQueue;
    std::stable_sort(w.begin(), w.end(), [oldFits](const Want &a, const Want &b) {
        if (oldFits) return (int32_t)(a.m->next - b.m->next) < 0;
        return fitsched::before(a.m->fitted, a.m->next, b.m->fitted, b.m->next);
    });
    const double f0 = g_clock;
    g_rayDeadline = f0 + fitsched::GROUND_RAY_MS;
    int fits = 0, cuts = 0;
    for (const Want &x : w) {
        if (oldFits ? fits >= fitsched::FITS_PER_FRAME || g_clock >= fitsched::REFIT_BUDGET_MS
                    : !fitsched::mayStart(fits, 0, g_clock, g_clock - f0))
            break;
        Model &m = *x.m;
        if (x.cut) {
            if (cuts >= 2) continue;
            cuts++;
            if (recut(m)) fits++;
            continue;
        }
        if (!fit(m, x.x, x.y, x.z, x.want)) { // rays spent: the others next frame
            if (!oldFits && ++m.pend >= fitsched::PENDING_TURNS) m.pend = 0, m.next = g_now;
            break;
        }
        m.pend = 0;
        fits++;
        m.facing = x.want - m.drapeFacing;
    }
    g_fitsMax = std::max(g_fitsMax, g_clock - f0);
    if (!g_oldQueue && !g_group.list.empty())
        for (cuts = 0; cuts < 2; cuts++) { // models.cpp: the first always, the second within the budget
            if (cuts && g_clock >= fitsched::REFIT_BUDGET_MS) break;
            const int i = g_group.nextCut(g_now, 1);
            if (i < 0) break;
            recut(g_m[i]);
        }
    g_frames++, g_frameSum += g_clock, g_frameMax = std::max(g_frameMax, g_clock);
}
static void run(int frames) {
    for (int f = 0; f < frames; f++) tick();
}

static ShapeSpec ring(float r, float fill = 0, float zCut = 0, uint32_t group = 7, int kind = ringmodel::CIRCLE,
                      float b = 0) {
    ShapeSpec s = circle(r, group);
    s.kind = (char)kind, s.b = b, s.fill = fill, s.zCut = zCut;
    shapepath::normalizeSpec(s);
    return s;
}
// spawnGroundShape + DP_AttachGroundShape: shown flat until its first fit.
static int attach(float x, float y, const ShapeSpec &s, float turn = 0, bool follow = false) {
    int i = 0;
    while (g_m[i].id) i++;
    Model &m = g_m[i];
    m = Model{};
    m.id = g_nextId++, m.spec = s, m.follow = follow;
    m.ux = x, m.uy = y, m.uturn = turn;
    m.x = x, m.y = y, m.z = groundAt(x, y);
    m.ax = m.x, m.ay = m.y, m.az = m.z;
    m.facing = m.drapeFacing = m.fitFacing = turn;
    m.next = g_now;
    m.sx = x, m.sy = y, m.stillSince = g_now;
    if (s.merge) g_group.join(i);
    return i;
}
static void remove(int i) {
    if (g_m[i].spec.merge) g_group.leave(i);
    g_m[i].id = 0;
}
// DP_UpdateGroundShape.
static void update(int i, const ShapeSpec &s) {
    Model &m = g_m[i];
    if (memcmp(&s, &m.spec, sizeof s) == 0) return;
    const bool was = m.spec.merge != 0, group = was && s.merge == m.spec.merge;
    if (was && !group) g_group.leave(i);
    m.spec = s;
    if (s.merge && !group) g_group.join(i);
    m.force = true, m.next = g_now;
}

// The merged shapes whose drawn file is not the cut of their group as drawn now, or not
// fitted, or still waiting: 0 when the union is right everywhere.
static int wrong(bool verbose = false) {
    int n = 0;
    for (int i : g_group.list) {
        const Model &m = g_m[i];
        const shapemerge::Group::Slot &st = g_group.s[i];
        bool bad = !m.fitted || st.dirty || m.file < 0 || st.mesh.v.empty();
        if (!bad) {
            Mesh mesh = st.mesh;
            std::vector<shapemerge::Other> others;
            g_group.others(i, m.x, m.y, others);
            shapemerge::Result c =
                shapemerge::applySafe(mesh, st.mesh, m.x, m.y, m.z, m.facing, m.drapeFacing, others, &m.spec);
            const Mesh &f = g_files[m.file];
            bad = (st.base ^ c.hash * MIX) != m.key || f.t != mesh.t || f.v.size() != mesh.v.size();
            for (size_t k = 0; !bad && k < mesh.v.size(); k++) bad = f.v[k].u != mesh.v[k].u; // 1.1: the fade's alphas
            if (bad && getenv("WRONG_DEBUG")) {
                printf("  wrong %d: key %d t %d (%zu/%zu) v %zu/%zu fade %.1f a %.1f zc %.1f merge %d at %.2f,%.2f z %.2f\n", i, (st.base ^ c.hash * MIX) != m.key, f.t != mesh.t, f.t.size(), mesh.t.size(), f.v.size(), mesh.v.size(), m.spec.fadeIn, m.spec.a, m.spec.zCut, m.spec.merge, m.x, m.y, m.z);
                for (const shapemerge::Other &o : others) printf("    other at %.2f,%.2f z %.2f over %d kind %d a %.1f zc %.1f\n", o.x, o.y, o.z, o.over, o.kind, o.a, o.zCut);
            }
        }
        if (bad && verbose)
            printf("  wrong: slot %d id %d fitted %d dirty %d at %.2f,%.2f fitted at %.2f,%.2f\n", i, m.id, m.fitted,
                   st.dirty, m.x, m.y, m.ax, m.ay);
        n += bad;
    }
    return n;
}
} // namespace gsim

// A ring that moved less than its fit's `move` (or twice before its fit: rays spent) and
// stopped: its neighbours were cut around where it had been, and so was it, for good (the
// group only heard of it at its fits). 11 Dec 2026.
static void testDriftTold() {
    using namespace gsim;
    reset();
    int a = attach(0, 0, ring(10)), b = attach(12, 0, ring(8));
    run(60);
    CHECK(wrong(true) == 0);
    g_m[b].ux -= 0.6f; // under `move`: no new fit
    run(60);
    CHECK(g_m[b].ax == 12.0f); // not fitted again
    CHECK(wrong(true) == 0);   // but a and b cut again where b is now
    // Two moves before a fit: 1.2 yards away, then back to 0.5 from its fit.
    g_m[b].ux += 1.2f;
    tick();
    g_m[b].ux -= 1.1f;
    run(60);
    CHECK(wrong(true) == 0);
    // Away and back to where it last told, while the other was cut around it.
    const long before = g_recuts + g_same;
    g_m[b].ux += 0.6f;
    for (int f = 0; f < 3; f++) tick();
    g_m[b].ux -= 0.6f;
    run(60);
    CHECK(wrong(true) == 0);
    CHECK(g_recuts + g_same > before);
    (void)a;
}

// A new zCut, hole or angle that keeps the reach is told too.
static void testSameReachChange() {
    using namespace gsim;
    reset(true);
    int a = attach(0, 0, ring(10, 0.2f, 1.5f)), b = attach(9, 0, ring(8, 0.2f));
    run(60);
    CHECK(wrong(true) == 0);
    update(a, ring(10, 0.2f, 4.0f)); // zCut 1.5 -> 4 on hills: hides more of b
    run(60);
    CHECK(wrong(true) == 0);
    update(a, ring(10, 0.2f, 4.0f, 7, ringmodel::CIRCLE, 6)); // a hole of 6
    run(60);
    CHECK(wrong(true) == 0);
    (void)b;
}

// Marks only go where the change can reach the triangles: a small ring moving in the
// empty middle of a big ring without fill does not cut the big one again; across its edge
// it does. With a fill, a younger shape moving inside does not either (it does not hide
// the older one's fill); an older one does.
static void testNarrowMarks() {
    using namespace gsim;
    for (int filled = 0; filled < 2; filled++) {
        reset();
        int big = attach(0, 0, ring(16, filled ? 0.2f : 0)), small = attach(2, 0, ring(3, filled ? 0.2f : 0));
        run(60);
        CHECK(wrong(true) == 0);
        bool marked = false;
        const uint64_t mark0 = g_group.marks; // marked since (it may be cut in the same tick)
        for (int f = 0; f < 120; f++) { // 2 -> 5 yards, well inside, stopping half way
            if (f < 30 || (f >= 60 && f < 90)) g_m[small].ux += 0.05f;
            tick();
            marked |= g_group.s[big].markedAt > mark0;
        }
        CHECK(wrong(true) == 0);
        CHECK(!marked);
        for (int f = 0; f < 120; f++) { // 5 -> 17: across the big one's edge
            if (f < 60) g_m[small].ux += 0.2f;
            tick();
            marked |= g_group.s[big].markedAt > mark0;
        }
        CHECK(wrong(true) == 0);
        CHECK(marked);
    }
    // Older small ring inside a filled one: it hides the big one's fill, so it is marked.
    reset();
    int small = attach(2, 0, ring(3, 0.2f)), big = attach(0, 0, ring(16, 0.2f));
    run(60);
    bool marked = false;
    const uint64_t mark0 = g_group.marks; // marked since (it may be cut in the same tick)
    for (int f = 0; f < 90; f++) {
        if (f < 30) g_m[small].ux += 0.05f;
        tick();
        marked |= g_group.s[big].markedAt > mark0;
    }
    CHECK(marked);
    CHECK(wrong(true) == 0);
    (void)big;
    // A small ring all inside an older plain circle: a third ring walking across it does not
    // mark it (all hidden anyway); the circle walking away does, and it shows again.
    for (int zc = 0; zc < 2; zc++) {
        reset();
        int cover = attach(0, 0, ring(14, 0.2f, zc ? 3.0f : 0)), in = attach(3, 0, ring(4, 0.2f)),
            walker = attach(-12, 0, ring(6, 0.2f));
        run(60);
        CHECK(wrong(true) == 0);
        marked = false;
        const uint64_t mark0 = g_group.marks; // marked since (it may be cut in the same tick)
        for (int f = 0; f < 150; f++) {
            if (f < 120) g_m[walker].ux += 0.2f; // -12 -> 12, across the small one
            tick();
            marked |= g_group.s[in].markedAt > mark0;
        }
        CHECK(wrong(true) == 0);
        CHECK(marked == (zc == 1)); // a zCut circle does not hide all its disc: marked
        for (int f = 0; f < 150; f++) {
            if (f < 120) g_m[cover].uy += 0.25f; // away: the small ring shows
            tick();
        }
        CHECK(wrong(true) == 0);
    }
}

// The same shapes coming in the same order, with another timing (all in a frame, one by
// one, fits cut short by the ray budget, colours changed on the way, a ring resized and
// back, rings fitted before they join): the same files drawn at the end.
static void testTimingIndependent() {
    using namespace gsim;
    struct P {
        float x, y, r, fill, zCut;
    };
    std::vector<P> pack;
    srand(5);
    auto rnd = [] { return (float)rand() / (float)RAND_MAX; };
    for (int i = 0; i < 12; i++) pack.push_back({20 * rnd(), 20 * rnd(), 4 + 8 * rnd(), i % 3 ? 0.0f : 0.2f, i % 2 ? 3.0f : 0.0f});
    std::vector<uint64_t> ref;
    for (int variant = 0; variant < 5; variant++) {
        reset(true, variant == 2 || variant == 4 ? 3 : 0);
        srand(100 + variant);
        std::vector<int> slots;
        for (size_t i = 0; i < pack.size(); i++) {
            const P &p = pack[i];
            ShapeSpec s = ring(p.r, p.fill, p.zCut);
            if (variant == 4) s.merge = 0; // fitted alone first, joined later
            slots.push_back(attach(p.x, p.y, s));
            if (variant >= 1) run(variant == 1 ? 7 : 1 + rand() % 12);
            if (variant >= 2 && i > 2) { // a colour change and a resize that comes back
                int k = slots[rand() % slots.size()];
                ShapeSpec c = g_m[k].spec;
                c.r = 0.5f;
                shapepath::normalizeSpec(c);
                update(k, c);
                run(rand() % 4);
                ShapeSpec big = c;
                big.a += 3;
                shapepath::normalizeSpec(big);
                update(k, big);
                run(rand() % 4);
            }
        }
        if (variant == 4)
            for (int k : slots) {
                ShapeSpec s = g_m[k].spec;
                s.merge = 7;
                update(k, s);
            }
        for (size_t i = 0; i < slots.size(); i++) { // every spec back to the pack's
            const P &p = pack[i];
            update(slots[i], ring(p.r, p.fill, p.zCut));
        }
        run(400);
        CHECK(wrong(true) == 0);
        std::vector<uint64_t> keys;
        for (int k : slots) keys.push_back(g_m[k].key);
        if (variant == 0) ref = keys;
        else
            for (size_t i = 0; i < keys.size(); i++)
                if (keys[i] != ref[i]) {
                    printf("FAIL timing variant %d: ring %u cut differently\n", variant, (unsigned)i);
                    g_fail++;
                }
    }
}

// Random histories (comings, goings, colours, sizes, zCut, merge on and off, moves over and
// under `move`, rebuilds made before the old ring goes, cones turning with their unit, fits
// cut short): once all is still, every merged shape draws its group's cut.
// The stall of 11 Dec (Molten Core, Garr's pack: 22 still rings of 20-23 yards without fill,
// all marked and never cut for a minute): cuts alone queued among the fits waited behind the
// update's budget (spent before the fits) and behind a fit always cut short by the ray budget
// (sorted first: its drape_next never moves). Now they have their own queue: always drained.
static void testRecutStall() {
    using namespace gsim;
    for (int variant = 0; variant < 3; variant++) // budget spent, a stuck fit, both
        for (int old = 1; old >= 0; old--) {
            reset();
            srand(42);
            auto rnd = [] { return (float)rand() / (float)RAND_MAX; };
            std::vector<int> rings;
            for (int i = 0; i < 22; i++) { // 8 within 10 yards, the others around
                const float a = 6.2832f * rnd(), d = i < 8 ? 10 * rnd() : 10 + 20 * rnd();
                rings.push_back(attach(d * cosf(a), d * sinf(a), ring(20 + 3 * rnd(), 0)));
            }
            run(200);
            CHECK(wrong(true) == 0);
            CHECK(g_group.waiting() == 0);
            g_oldQueue = old != 0;
            if (variant != 0) g_stuckFit = attach(40, 0, ring(15, 0, 0, 0)); // not merged
            run(5);
            g_budgetSpent = variant != 1;
            // Marks: a ring joins (shown flat: no fit), two drift half a yard and stop.
            const int joined = attach(3, 3, ring(21, 0));
            g_m[rings[0]].ux += 0.5f, g_m[rings[3]].uy -= 0.5f;
            int waitedMax = 0;
            for (int f = 0; f < 600; f++) tick(), waitedMax = std::max(waitedMax, g_group.waiting());
            CHECK(waitedMax > 0);
            if (old) CHECK(g_group.waiting() > 0); // the stall, as in the game
            else CHECK(g_group.waiting() == 0);
            // Every waiting ring cut against the group as drawn now (the joined one flat).
            if (!old) {
                g_budgetSpent = false, g_stuckFit = -1;
                run(120);
                CHECK(wrong(true) == 0);
            }
            (void)joined;
        }
}

// The flat rings of 11 Dec (Molten Core, Garr's pack, drapeVersion 2): 22 rings of 22-23
// yards without fill made in one frame, 8 on mobs walking at 1-1.5 yards/s within 10 yards,
// 14 on still mobs 10-110 yards away; the update's work before the fits took 3 ms or more
// (three game clients open). The fits had only the update's 3 ms from its start, so they
// hardly ever started: 5 of 22 fitted after minutes in game, the others drawn flat at the
// mob's height, under the rocks, and never cut either. Now (fitsched_core.h) every ring is
// fitted within a second, shapes never fitted first, the edges of the still ones after.
// Prints the frame's simulated time before and after (`fits` share: at most the ray budget
// and one fit's work, as before).
static int starvedRun(bool old, double pre0, double pre1, int *fittedAt, bool print) {
    using namespace gsim;
    reset(true);
    g_costed = true, g_oldFits = old, g_preMs = pre0, g_preMs2 = pre1;
    srand(1211);
    auto rnd = [](float a, float b) { return a + (b - a) * (float)rand() / (float)RAND_MAX; };
    struct Walker {
        int i;
        float hx, hy, speed, heading;
    };
    std::vector<Walker> walkers;
    std::vector<int> rings;
    for (int k = 0; k < 22; k++) {
        ShapeSpec s = circle(rnd(22, 23));
        s.fill = 0, s.edge = rnd(0.35f, 0.9f);
        shapepath::normalizeSpec(s);
        const float a = rnd(0, 6.2832f), d = k < 8 ? rnd(0, 10) : rnd(10, 110);
        const int i = attach(d * cosf(a), d * sinf(a), s);
        rings.push_back(i);
        if (k < 8) walkers.push_back({i, 0, 0, rnd(1, 1.5f), rnd(0, 6.2832f)});
    }
    auto fitted = [&] {
        int n = 0;
        for (int i : rings) n += g_m[i].fitted;
        return n;
    };
    auto walk = [&](bool on) {
        for (Walker &k : walkers) {
            if (!on) continue;
            Model &m = g_m[k.i];
            if (rand() % 60 == 0) k.heading += rnd(-1.5f, 1.5f);
            if (hypotf(m.ux - k.hx, m.uy - k.hy) > 10) k.heading = atan2f(k.hy - m.uy, k.hx - m.ux);
            m.ux += k.speed * 0.016f * cosf(k.heading), m.uy += k.speed * 0.016f * sinf(k.heading);
        }
    };
    *fittedAt = -1;
    int at1s = 0;
    for (int f = 1; f <= 600; f++) {
        walk(true);
        tick();
        if (*fittedAt < 0 && fitted() == 22) *fittedAt = f;
        if (f == 62) at1s = fitted(); // 1 s at 60 fps
    }
    const double mean = g_frameSum / (double)g_frames, worst = g_frameMax, fitsWorst = g_fitsMax;
    const long rays = g_raysCast;
    // The walkers stop: every ring fitted with its edges and cut against the group as drawn.
    walk(false);
    run(120);
    int edged = 0;
    for (int i : rings) edged += g_m[i].edges;
    if (print)
        printf("starved fits %s, work before the fits %.1f-%.1f ms: %d/22 fitted at 1 s, all at %s%d frames; "
               "frame %.2f ms mean, %.2f worst (fits %.2f worst), %ld rays; after a stop: %d with edges, %d wrong\n",
               old ? "before" : "after ", pre0, pre1, at1s, *fittedAt < 0 ? "never " : "", *fittedAt < 0 ? 0 : *fittedAt,
               mean, worst, fitsWorst, rays, edged, wrong());
    if (!old) {
        CHECK(edged == 22);
        CHECK(wrong(true) == 0);
        CHECK(fitsWorst <= fitsched::GROUND_RAY_MS + 2 * FIT_MS + 0.05); // the fits' share as before
    }
    return at1s;
}
static void testStarvedFits(bool print) {
    int at;
    CHECK(starvedRun(true, 3.0, 3.8, &at, print) < 22); // the bug: never all fitted (0 here)
    CHECK(starvedRun(false, 3.0, 3.8, &at, print) == 22 && at > 0 && at <= 62);
    // The same with a light update (0.5-1 ms before the fits): as fast as before, or faster.
    int before, after;
    starvedRun(true, 0.5, 1.0, &before, print);
    starvedRun(false, 0.5, 1.0, &after, print);
    CHECK(after > 0 && (before < 0 || after <= before));
}

static void testRandomHistories() {
    using namespace gsim;
    int bad = 0;
    for (unsigned seed = 1; seed <= 80; seed++) {
        reset(seed % 2 == 0, seed % 3 == 0 ? 3 : 0);
        srand(seed);
        auto rnd = [](float a, float b) { return a + (b - a) * (float)rand() / (float)RAND_MAX; };
        for (int f = 0; f < 400; f++) {
            std::vector<int> live;
            for (int i = 0; i < N; i++)
                if (g_m[i].id) live.push_back(i);
            const int e = rand() % 24;
            const int k = live.empty() ? -1 : live[rand() % live.size()];
            if (e < 3 && live.size() < 18) {
                const bool cone = rand() % 4 == 0;
                ShapeSpec s = cone ? ring(rnd(5, 12), 0.2f, 0, 7, ringmodel::CONE, 120) : ring(rnd(4, 14), rand() % 2 ? 0.2f : 0, rand() % 3 ? 0 : 3.0f);
                if (seed % 4 == 1 || rand() % 3 == 0) { // 1.1: halos (fadeIn): newer shapes moving in them recut them
                    s.fill = 0, s.fillEnd = 0.5f, s.fadeIn = rnd(1, 3);
                    shapepath::normalizeSpec(s);
                }
                attach(rnd(0, 20), rnd(0, 20), s, rnd(0, 6.28f), cone);
            } else if (k < 0) {
            } else if (e == 3) {
                remove(k);
            } else if (e == 4) { // rebuilt: the new ring made before the old one goes
                Model o = g_m[k];
                attach(o.ux, o.uy, o.spec, o.uturn, o.follow);
                remove(k);
            } else if (e < 7) {
                ShapeSpec s = g_m[k].spec;
                s.r = (float)(rand() % 3) / 2;
                shapepath::normalizeSpec(s);
                update(k, s);
            } else if (e < 9) {
                ShapeSpec s = g_m[k].spec;
                s.a = (float)(int)rnd(4, 14), s.zCut = rand() % 2 ? 0 : 3.0f;
                shapepath::normalizeSpec(s);
                update(k, s);
            } else if (e == 9) {
                ShapeSpec s = g_m[k].spec;
                s.merge = s.merge ? 0 : 7;
                update(k, s);
            } else if (e < 13) {
                const float a = rnd(0, 6.28f);
                g_m[k].ux += 1.2f * cosf(a), g_m[k].uy += 1.2f * sinf(a);
            } else if (e < 16) {
                g_m[k].ux += rnd(-0.4f, 0.4f), g_m[k].uy += rnd(-0.4f, 0.4f);
            } else if (e < 18) {
                g_m[k].uturn += rnd(-0.3f, 0.3f);
            }
            tick();
        }
        g_pendingOdds = 0;
        run(300);
        const int w = wrong(seed == 1 || (getenv("WRONG_DEBUG") && atoi(getenv("WRONG_DEBUG")) == (int)seed));
        if (w) {
            if (bad < 5) printf("FAIL history seed %u: %d merged shapes not cut as their group is drawn\n", seed, w);
            bad++;
        }
    }
    CHECK(bad == 0);
}

// The triangles (indices) of a model file's view, as WoW reads them: header 0x4C views
// (count, offset), view + 8 the triangle indices' count.
static uint32_t fileTriangles(const std::vector<uint8_t> &f) {
    uint32_t view, n;
    memcpy(&view, &f[0x50], 4);
    memcpy(&n, &f[view + 8], 4);
    return n;
}

static bool drawsNothing(const Mesh &m) {
    for (size_t t = 0; t + 2 < m.t.size(); t += 3) {
        const ringmodel::MV &a = m.v[m.t[t]], &b = m.v[m.t[t + 1]], &c = m.v[m.t[t + 2]];
        if (fabsf((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) > 1e-6f) return false;
    }
    return true;
}

// The 11 Dec 2026 crash (ERROR #132 at 0x707CE2, reading 0): a merged ring all inside an
// older one of its group lost every triangle, and its file had a view with a batch and no
// triangle (Spells\DPRingG_159: 291 vertices, 0 triangles), which the game's draw list
// cannot draw. Now: one triangle of no area, a file with triangles, nothing drawn.
static void testAllInside() {
    struct Case {
        std::vector<Shape> v;
        bool none; // the last shape is all inside: nothing of it left but the empty triangle
    };
    const std::vector<Case> cases = {
        {{{circle(20), 0, 0, 0, {}}, {circle(8), 2, 1, 0, {}}}, true},        // small inside big
        {{{circle(20), 0, 0, 0, {}}, {cone(10, 90), 1, 1, 2.0f, {}}}, true},   // cone inside a circle
        {{{circle(12), 5, 5, 0, {}}, {circle(12), 5, 5, 0.7f, {}}}, false},    // the same ring twice
        {{{circle(10), 0, 0, 0, {}}, {circle(10), 6, 0, 0, {}}, {circle(10), 3, 0, 0, {}}}, false}, // covered by two
    };
    for (const Case &c : cases) {
        std::vector<shapemerge::Result> res;
        std::vector<Mesh> m = mergeAll(c.v, &res);
        const Mesh &last = m.back();
        CHECK(!res.back().whole);
        CHECK(ringmodel::fileSafe(last));
        if (c.none) {
            CHECK(last.t.size() == 3 && drawsNothing(last));
            CHECK(fileTriangles(ringmodel::drapedFile(c.v.back().s, last)) == 3);
        }
        for (size_t i = 0; i < m.size(); i++) CHECK(fileTriangles(ringmodel::drapedFile(c.v[i].s, m[i])) >= 3);
    }
    // A mesh without triangles (or vertices) never makes a file without triangles.
    Mesh empty;
    CHECK(!ringmodel::fileSafe(empty));
    CHECK(fileTriangles(ringmodel::drapedFile(circle(5), empty)) == 3);
    Mesh noTri = draped({circle(5), 0, 0, 0, {}});
    noTri.t.clear(), noTri.fillEnd = 0;
    CHECK(fileTriangles(ringmodel::drapedFile(circle(5), noTri)) == 3);
    // fileSafe: what the file can hold.
    Mesh m = draped({circle(5), 0, 0, 0, {}});
    CHECK(ringmodel::fileSafe(m));
    Mesh bad = m;
    bad.t[4] = (uint16_t)bad.v.size();
    CHECK(!ringmodel::fileSafe(bad));
    bad = m;
    bad.t.pop_back();
    CHECK(!ringmodel::fileSafe(bad));
    bad = m;
    bad.fillEnd = (uint32_t)bad.t.size() + 3;
    CHECK(!ringmodel::fileSafe(bad));
}

// A cut that is not a safe file is not drawn: the shape stays whole. A fan of 21,000
// triangles (63,000 indices) around a point inside another shape becomes 42,000 quads'
// triangles (126,000 indices): past the submesh's 16-bit index count.
static void testUnsafeCutDrawnWhole() {
    Mesh fan;
    const int n = 21000;
    fan.v.push_back({0, 0, 0, 0.5f, 0});
    for (int i = 0; i <= n; i++) {
        float a = 2 * PI * (float)i / (float)n;
        fan.v.push_back({10 * cosf(a), 10 * sinf(a), 0, 0.5f, 0});
    }
    for (int i = 0; i < n; i++) {
        fan.t.push_back(0);
        fan.t.push_back((uint16_t)(1 + i));
        fan.t.push_back((uint16_t)(2 + i));
    }
    fan.fillEnd = 0, fan.fillVerts = 0;
    CHECK(ringmodel::fileSafe(fan));
    std::vector<shapemerge::Other> others = {shapemerge::other(circle(1), 0, 0, 0, 0, nullptr, true)};
    Mesh raw = fan;
    shapemerge::apply(raw, 0, 0, 0, 0, 0, others);
    CHECK(!ringmodel::fileSafe(raw)); // what the plain cut would have written
    Mesh m = fan;
    shapemerge::Result r = shapemerge::applySafe(m, fan, 0, 0, 0, 0, 0, others);
    CHECK(r.whole && r.hash == shapemerge::Result{}.hash);
    CHECK(m.t == fan.t && m.v.size() == fan.v.size() && m.fillEnd == fan.fillEnd);
}

// Random packs (circles, donuts, cones, rects; duplicates, shapes inside others): every
// mesh is a file the game can draw.
static void testRandomPacks() {
    srand(1211);
    auto rnd = [](float a, float b) { return a + (b - a) * (float)rand() / (float)RAND_MAX; };
    int unsafe = 0, emptyBefore = 0;
    for (int k = 0; k < 150; k++) {
        std::vector<Shape> v;
        const int count = 2 + rand() % 9;
        for (int i = 0; i < count; i++) {
            ShapeSpec s;
            switch (rand() % 4) {
            case 0: s = circle(rnd(2, 20)); break;
            case 1: s = cone(rnd(3, 20), rnd(30, 300)); break;
            case 2:
                s = circle(rnd(6, 20));
                s.b = rnd(1, s.a - 2); // donut
                shapepath::normalizeSpec(s);
                break;
            default:
                s = circle(1);
                s.kind = ringmodel::RECT, s.a = rnd(3, 15), s.b = rnd(0, 3), s.c = rnd(2, 8);
                shapepath::normalizeSpec(s);
            }
            if (i && rand() % 4 == 0) v.push_back(v[rand() % i]); // the same shape again
            else v.push_back({s, rnd(-6, 6), rnd(-6, 6), rnd(0, 2 * PI), {}});
        }
        std::vector<shapemerge::Result> res;
        std::vector<Mesh> m = mergeAll(v, &res);
        for (size_t i = 0; i < m.size(); i++) {
            if (!ringmodel::fileSafe(m[i]) || fileTriangles(ringmodel::drapedFile(v[i].s, m[i])) < 3) unsafe++;
            if (drawsNothing(m[i])) emptyBefore++;
        }
    }
    CHECK(unsafe == 0);
    CHECK(emptyBefore > 0); // the case that crashed did come up
    if (unsafe || !emptyBefore) printf("random packs: %d unsafe, %d all inside\n", unsafe, emptyBefore);
}

// --- 1.1 fadeIn: the fade from the contour, merged from the group's outline ----------------

static float alphaOf(float u) { return (u * ringmodel::FILL_W - 0.5f) / (float)(ringmodel::FILL_W - 1); }

// The fill's alpha a mesh drawn at (x, y) has at a world point, as the game draws it (between
// its triangle's vertices); -1 when its fill does not cover it.
static float fillAlphaAt(const Mesh &m, float x, float y, float px, float py) {
    const float qx = px - x, qy = py - y;
    for (size_t k = 0; k + 2 < m.fillEnd; k += 3) {
        const ringmodel::MV &a = m.v[m.t[k]], &b = m.v[m.t[k + 1]], &c = m.v[m.t[k + 2]];
        const float den = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
        if (fabsf(den) < 1e-7f) continue;
        const float l1 = ((b.y - c.y) * (qx - c.x) + (c.x - b.x) * (qy - c.y)) / den;
        const float l2 = ((c.y - a.y) * (qx - c.x) + (a.x - c.x) * (qy - c.y)) / den, l3 = 1 - l1 - l2;
        if (l1 < -1e-5f || l2 < -1e-5f || l3 < -1e-5f) continue;
        return l1 * alphaOf(a.u) + l2 * alphaOf(b.u) + l3 * alphaOf(c.u);
    }
    return -1;
}

static ShapeSpec halo(ShapeSpec s, float fadeIn, float r = 1, float g = 0.2f, float b = 0.1f) {
    s.fill = 0, s.fillEnd = 0.6f, s.fadeIn = fadeIn, s.r = r, s.g = g, s.bl = b;
    shapepath::normalizeSpec(s);
    return s;
}

// A shape's depth inside its own contour at a world point (contourDepth), or very negative.
static float depthOf(const Shape &sh, float px, float py) { return shapemerge::depth(otherOf(sh, false), px, py, sh.z); }

// Alone: over a grid, the alpha drawn is fadeAlpha of the depth inside the contour (within
// tol), nothing to see deeper than fadeIn, the fill only a band (no vertex deeper than
// fadeIn + a sample step).
static void checkFadeAlone(const Shape &sh, float tol, const char *name) {
    const std::vector<Mesh> m = mergeAll({sh});
    const float re = shapemerge::reach(sh.s), f = sh.s.fadeIn;
    float worst = 0, deepest = -1;
    int n = 0, bad = 0;
    for (float py = sh.y - re; py <= sh.y + re; py += 0.21f)
        for (float px = sh.x - re; px <= sh.x + re; px += 0.21f) {
            const float d = depthOf(sh, px, py);
            if (d < 0.05f) continue;
            float a = fillAlphaAt(m[0], sh.x, sh.y, px, py);
            a = a < 0 ? 0 : a;
            const float want = ringmodel::fadeAlpha(sh.s, d), err = fabsf(a - want);
            n++, worst = fmaxf(worst, err);
            bad += err > tol || (d > f + 0.4f && a > 0.02f);
            if ((err > tol || (d > f + 0.4f && a > 0.02f)) && getenv("FADE_DEBUG")) printf("    off %s (%.2f, %.2f): depth %.2f drawn %.3f want %.3f\n", name, px - sh.x, py - sh.y, d, a, want);
        }
    for (size_t i = 0; i < m[0].fillVerts; i++) {
        const ringmodel::MV &v = m[0].v[i];
        deepest = fmaxf(deepest, depthOf(sh, sh.x + v.x, sh.y + v.y));
    }
    CHECK(n > 100 && bad == 0);
    CHECK(deepest <= f + ringmodel::drapeStep(ringmodel::shapeExtent(sh.s)) + 0.01f);
    CHECK(ringmodel::fileSafe(m[0]));
    if (bad || deepest > f + 2) printf("  fade alone %s: %d of %d points off (worst %.3f), deepest fill vertex %.2f\n", name, bad, n, worst, deepest);
}

static void testFadeAlone() {
    Outline wall; // a circle of 12 cut to 6-8 yards over a quarter (walls), line of sight
    wall.full = 12;
    for (int i = 0; i < 32; i++) {
        const float a = 2 * PI * (float)i / 32;
        wall.a.push_back(a), wall.r.push_back(a > 0.6f && a < 2.2f ? (i % 2 ? 6.0f : 8.0f) : 12.0f);
    }
    ShapeSpec los = halo(circle(12), 2);
    los.los = true, los.losRays = 32;
    shapepath::normalizeSpec(los);
    ShapeSpec rect = circle(5);
    rect.kind = ringmodel::RECT, rect.a = 10, rect.b = 2, rect.c = 6;
    shapepath::normalizeSpec(rect);
    checkFadeAlone({halo(circle(12), 2), 3, 4, 0, {}}, 0.03f, "circle");
    checkFadeAlone({halo(gsim::ring(12, 0, 0, 7, ringmodel::CIRCLE, 6), 2), 0, 0, 0, {}}, 0.03f, "donut");
    checkFadeAlone({halo(cone(12, 90), 1.5f), 0, 0, 0.7f, {}}, 0.1f, "cone");
    checkFadeAlone({halo(cone(10, 180), 2), 0, 0, 0, {}}, 0.1f, "half disc");
    checkFadeAlone({halo(rect, 1), 1, 1, 0.4f, {}}, 0.06f, "rect");
    checkFadeAlone({los, 0, 0, 0.3f, wall}, 0.04f, "line of sight");
    // The outline's walls carry the band: just inside the cut, fillEnd.
    {
        const Shape sh{los, 0, 0, 0, wall};
        const Mesh m = mergeAll({sh})[0];
        const float a = 1.4f, r = wall.at(a) - 0.05f;
        CHECK(fabsf(fillAlphaAt(m, 0, 0, r * cosf(a), r * sinf(a)) - 0.6f) < 0.03f);
    }
    // A fill under the band (fill > 0): fill from fadeIn in, fillEnd on the contour.
    {
        ShapeSpec s = halo(circle(12), 3);
        s.fill = 0.1f;
        shapepath::normalizeSpec(s);
        const Mesh m = mergeAll({{s, 0, 0, 0, {}}})[0];
        CHECK(fabsf(fillAlphaAt(m, 0, 0, 2, 1) - 0.1f) < 0.01f);
        CHECK(fabsf(fillAlphaAt(m, 0, 0, 11.98f, 0) - 0.6f) < 0.01f);
        CHECK(fabsf(fillAlphaAt(m, 0, 0, 10.5f, 0) - 0.35f) < 0.01f);
    }
    // Flat (DP_ShapeModelPath): the same band.
    {
        const ShapeSpec s = halo(circle(12), 2);
        const Mesh m = ringmodel::shapeMesh(s, 0);
        CHECK(fabsf(fillAlphaAt(m, 0, 0, 11.99f, 0) - 0.6f) < 0.01f && fillAlphaAt(m, 0, 0, 5, 0) < 0);
        CHECK(fabsf(fillAlphaAt(m, 0, 0, 0, 11.0f) - 0.3f) < 0.01f);
    }
}

// Merged: over a grid around the group, the alpha drawn (all the shapes' fills) against the
// depth inside the union (the largest depth inside the shapes there): no point filled twice,
// the alpha within tol of fadeAlpha(that depth), nothing to see deeper than fadeIn inside the
// union (no ghost arc of a hidden edge), and no jump across a hidden piece of outline (an
// outline inside another shape: alpha on both sides 0.03 yard off it). Along the visible
// outline away from where outlines cross (fadeIn + 1 from the other shapes), the band is
// drawn by the shape whose edge it is (its colour). Returns the worst jump.
static float checkFadeGroup(const std::vector<Shape> &v, float tol, const char *name, bool print = false) {
    const std::vector<Mesh> m = mergeAll(v);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const Shape &sh : v) {
        const float re = shapemerge::reach(sh.s);
        x0 = fminf(x0, sh.x - re), x1 = fmaxf(x1, sh.x + re), y0 = fminf(y0, sh.y - re), y1 = fmaxf(y1, sh.y + re);
    }
    const float f = v[0].s.fadeIn;
    auto drawn = [&](float px, float py, int *by, int *count) {
        float a = 0;
        *count = 0, *by = -1;
        for (size_t i = 0; i < v.size(); i++) {
            const float x = fillAlphaAt(m[i], v[i].x, v[i].y, px, py);
            if (x >= 0) a += x, (*count)++, *by = (int)i;
        }
        return a;
    };
    auto unionDepth = [&](float px, float py) {
        float d = -1e30f;
        for (const Shape &sh : v) d = fmaxf(d, depthOf(sh, px, py));
        return d;
    };
    int n = 0, twice = 0, off = 0, ghost = 0, carrier = 0, carrierBad = 0;
    float worst = 0;
    for (float py = y0; py <= y1; py += 0.19f)
        for (float px = x0; px <= x1; px += 0.19f) {
            const float d = unionDepth(px, py);
            int by, count;
            const float a = drawn(px, py, &by, &count);
            if (d < -0.05f) {
                if (!clearOfOutlines(v, px, py)) continue; // (on an outline: past reach)
                off += count > 0 && a > 0.004f;
                if (count > 0 && a > 0.004f && getenv("FADE_DEBUG")) printf("    off %s (%.2f, %.2f): outside by %.2f drawn %.3f by %d\n", name, px, py, -d, a, by);
                continue;
            }
            // Off the outlines (0.12 yard): the sliver between a shape's chords and its true
            // outline, where another shape's cut stops, is no one's (as checkUnion).
            if (d < 0.05f || !clearOfOutlines(v, px, py)) continue;
            n++;
            twice += count > 1;
            const float err = fabsf(a - ringmodel::fadeAlpha(v[0].s, d));
            worst = fmaxf(worst, err);
            off += err > tol;
            if ((err > tol || (d > f + 0.4f && a > 0.02f)) && getenv("FADE_DEBUG")) printf("    off %s (%.2f, %.2f): depth %.2f drawn %.3f by %d want %.3f\n", name, px, py, d, a, by, ringmodel::fadeAlpha(v[0].s, d));
            ghost += d > f + 0.4f && a > 0.02f;
            // Away from the other shapes: the band of the shape whose outline is near.
            if (d < 0.5f * f) {
                int near = -1;
                bool clear = true;
                for (size_t i = 0; i < v.size(); i++) {
                    const float di = depthOf(v[i], px, py);
                    if (di > -1e29f && di >= 0 && di < 0.5f * f && near < 0) near = (int)i;
                    else if (di > -(f + 1)) clear = false;
                }
                if (near >= 0 && clear) carrier++, carrierBad += by != near;
            }
        }
    // Across the hidden pieces of outline: each shape's outline sampled where it is inside
    // another shape of the group.
    float jump = 0;
    int across = 0;
    for (size_t i = 0; i < v.size(); i++)
        for (float py = y0; py <= y1; py += 0.11f)
            for (float px = x0; px <= x1; px += 0.11f) {
                const float di = depthOf(v[i], px, py);
                if (fabsf(di) > 0.06f) continue; // on shape i's outline
                bool hidden = false;
                for (size_t j = 0; j < v.size(); j++) hidden |= j != i && depthOf(v[j], px, py) > 0.3f;
                if (!hidden) continue;
                // Along the gradient of i's depth (its normal there).
                const float e = 0.01f, gx = depthOf(v[i], px + e, py) - depthOf(v[i], px - e, py),
                            gy = depthOf(v[i], px, py + e) - depthOf(v[i], px, py - e), gl = hypotf(gx, gy);
                if (gl < 1e-4f) continue;
                const float nx = gx / gl * 0.03f, ny = gy / gl * 0.03f;
                int b1, c1, b2, c2;
                const float a1 = drawn(px + nx, py + ny, &b1, &c1), a2 = drawn(px - nx, py - ny, &b2, &c2);
                if (c1 != 1 || c2 != 1) continue; // (a cut's sliver within 0.03 yard: both)
                across++, jump = fmaxf(jump, fabsf(a1 - a2));
                if (fabsf(a1 - a2) >= 0.05f && getenv("FADE_DEBUG")) {
                    printf("    jump %s shape %d (%.2f, %.2f): %.3f by %d / %.3f by %d:", name, (int)i, px, py, a1, b1, a2, b2);
                    for (size_t k = 0; k < v.size(); k++) printf(" [%d: %.3f %.3f]", (int)k, fillAlphaAt(m[k], v[k].x, v[k].y, px + nx, py + ny), fillAlphaAt(m[k], v[k].x, v[k].y, px - nx, py - ny));
                    printf("\n");
                }
            }
    CHECK(n > 200 && twice == 0 && off == 0 && ghost == 0);
    CHECK(carrier > 20 && carrierBad == 0);
    CHECK(across > 10 && jump < 0.05f);
    for (const Mesh &x : m) CHECK(ringmodel::fileSafe(x));
    if (print || twice || off || ghost || carrierBad || jump >= 0.05f || across <= 10 || carrier <= 20)
        printf("  fade group %s: %d points, %d filled twice, %d off (worst %.3f), %d ghost, carrier %d/%d wrong, "
               "%d across hidden outlines (worst jump %.3f)\n",
               name, n, twice, off, worst, ghost, carrierBad, carrier, across, jump);
    return jump;
}

static void testFadeMerged() {
    const ShapeSpec pale = halo(circle(12), 2, 1, 1, 0.8f), red = halo(circle(9), 2);
    // A pale ring (first), a red one across its edge, a small red one inside its edge.
    checkFadeGroup({{pale, 0, 0, 0, {}}, {red, 15, 2, 0, {}}, {halo(circle(4), 2), -10, 1, 0, {}}}, 0.07f, "rings", true);
    // The red one first: the pale one's band where the red covers it is the red's.
    checkFadeGroup({{red, 15, 2, 0, {}}, {pale, 0, 0, 0, {}}}, 0.06f, "red first");
    // Nearly tangent rings (long hidden arcs crossing the bands at a slant).
    checkFadeGroup({{halo(circle(15), 2.5f), 0, 0, 0, {}}, {halo(circle(15), 2.5f), 28.5f, 0, 0, {}}}, 0.06f, "tangent");
    // A D ring (two half discs, turned) and a cone across a ring, on a facing.
    checkFadeGroup({{halo(cone(10, 180), 2), 0, 0, 0.6f, {}},
                    {halo(cone(7, 180), 2), 0, 0, 0.6f + PI, {}},
                    {halo(circle(8), 2), 9, -6, 0, {}}},
                   0.1f, "D ring");
    // Line of sight outlines.
    Outline o;
    o.full = 12;
    for (int i = 0; i < 32; i++) {
        const float a = 2 * PI * (float)i / 32;
        o.a.push_back(a), o.r.push_back(a > 2.6f && a < 3.8f ? 7.0f : 12.0f);
    }
    ShapeSpec los = halo(circle(12), 2);
    los.los = true, los.losRays = 32;
    shapepath::normalizeSpec(los);
    checkFadeGroup({{los, 0, 0, 0.2f, o}, {red, -12, 3, 0, {}}}, 0.06f, "line of sight");

    // Before (fadeIn 0, the fade from each shape's point, as DucielAggro dropped it): the
    // alpha jumps at the hidden edges. Measured for the record.
    {
        std::vector<Shape> v = {{pale, 0, 0, 0, {}}, {red, 15, 2, 0, {}}};
        for (Shape &sh : v) sh.s.fadeIn = 0, sh.s.fill = 0.0f, sh.s.fillEnd = 0.6f, shapepath::normalizeSpec(sh.s);
        const std::vector<Mesh> m = mergeAll(v);
        // Across the pale ring's edge inside the red one: the pale fill (its rim, 0.6) against
        // the red fill (fading from its point, about 0.25 there).
        float worst = 0;
        for (float t = -0.1f; t <= 0.25f; t += 0.02f) {
            const float ex = 12 * cosf(t), ey = 12 * sinf(t);
            if (hypotf(ex - 15, ey - 2) > 8.5f) continue;
            float a1 = 0, a2 = 0;
            for (size_t i = 0; i < 2; i++) {
                a1 += fmaxf(0, fillAlphaAt(m[i], v[i].x, v[i].y, ex - 0.08f * cosf(t), ey - 0.08f * sinf(t)));
                a2 += fmaxf(0, fillAlphaAt(m[i], v[i].x, v[i].y, ex + 0.08f * cosf(t), ey + 0.08f * sinf(t)));
            }
            worst = fmaxf(worst, fabsf(a1 - a2));
        }
        CHECK(worst > 0.2f); // what fadeIn removes
        printf("  fade group before (fade from the point): jump %.2f at the red ring's hidden edge\n", worst);
    }
}

// A halo all inside its group: nothing to see, one triangle left (ringmodel::fileSafe), a file
// with triangles. Its hash follows its band: a newer ring moving in an older one's band (its
// edge untouched) changes the older one's cut.
static void testFadeSafeAndHash() {
    const ShapeSpec big = halo(circle(20), 2), small = halo(circle(5), 2);
    // The small one first, deep inside the big one: its fill not cut, all of no alpha.
    const std::vector<Shape> v = {{small, 1, 1, 0, {}}, {big, 0, 0, 0, {}}};
    const std::vector<Mesh> m = mergeAll(v);
    CHECK(ringmodel::fileSafe(m[0]) && drawsNothing(m[0]));
    CHECK(fileTriangles(ringmodel::drapedFile(small, m[0])) >= 3);

    // A halo without edge (only its band shows a change): a newer ring through its outline.
    ShapeSpec bare = big;
    bare.edge = 0;
    shapepath::normalizeSpec(bare);
    const Shape a{bare, 0, 0, 0, {}};
    auto hashWith = [&](float x) {
        Mesh mm = draped(a);
        const Mesh uncut = mm;
        const Shape b{small, x, 0, 0, {}};
        return shapemerge::applySafe(mm, uncut, 0, 0, 0, 0, 0, {otherOf(b, false)}, &bare).hash;
    };
    CHECK(hashWith(16.0f) != hashWith(16.3f)); // through the outline: the band changes
    CHECK(hashWith(4.0f) == hashWith(4.3f));   // inside: the union is the big one, nothing changes
    CHECK(hashWith(12.0f) == hashWith(14.0f)); // in the band but inside: the same (its depth is less)
}

// The group's marks (shapemerge_group.h) with halos. A shape all inside an older halo never
// changes its alpha (the union there is the halo); one through its outline does, and with an
// edge that cuts its edge band too (marked so). Without edge: its band's hole marks it. The
// cuts stay right (wrong() compares the fade's alphas too).
static void testFadeMarks() {
    using namespace gsim;
    for (int edged = 0; edged < 2; edged++) {
        reset();
        ShapeSpec bs = halo(ring(20), 2);
        if (!edged) bs.edge = 0, shapepath::normalizeSpec(bs);
        const int big = attach(0, 0, bs), small = attach(2, 0, halo(ring(3), 2));
        run(60);
        CHECK(wrong(true) == 0);
        bool marked = false;
        const uint64_t mark0 = g_group.marks;
        for (int f = 0; f < 120; f++) { // 2 -> 13.4 yards: the mover reaches 16.4, the band starts at 18
            if (f < 60) g_m[small].ux += 0.19f;
            tick();
            marked |= g_group.s[big].markedAt > mark0;
        }
        CHECK(wrong(true) == 0);
        CHECK(!marked);
        for (int f = 0; f < 120; f++) { // 13.4 -> 19.4: through the outline
            if (f < 60) g_m[small].ux += 0.1f;
            tick();
            marked |= g_group.s[big].markedAt > mark0;
        }
        CHECK(wrong(true) == 0);
        CHECK(marked);
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "bench") == 0) {
        bench(argc > 2 ? atoi(argv[2]) : 2);
        return 0;
    }
    testInside();
    testTwoCircles();
    testThreeCircles();
    testConeAndCircle();
    testLineOfSight();
    testZCut();
    testAloneAndGroups();
    testHash();
    testDelta();
    testAllInside();
    testUnsafeCutDrawnWhole();
    testRandomPacks();
    testDriftTold();
    testSameReachChange();
    testNarrowMarks();
    testTimingIndependent();
    testRandomHistories();
    testRecutStall();
    testStarvedFits(true);
    testFadeAlone();
    testFadeMerged();
    testFadeSafeAndHash();
    testFadeMarks();
    if (g_fail) {
        printf("test_shapemerge: %d FAILED\n", g_fail);
        return 1;
    }
    printf("test_shapemerge: all passed\n");
    return 0;
}
