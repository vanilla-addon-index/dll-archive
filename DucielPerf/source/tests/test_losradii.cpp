// Ground shapes cut by the line of sight (1.1): src/modules/losradii_core.h (radii by
// direction, cache), the star mesh of ringmodel.h (Outline, zCut) and the spec fields of
// shapepath_core.h, against fake worlds (walls, a pillar, a cut floor) instead of
// CWorld::Intersect.
#include <stdio.h>

#include "../src/modules/losradii_core.h"
#include "../src/modules/shapepath_core.h"

static int g_fail;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
            g_fail++;                                                  \
        }                                                              \
    } while (0)

using losradii::CLEAR;
using losradii::HIT;
using losradii::REFUSED;
using losradii::RayResult;

static const float PI = 3.14159265359f;

// A wall along x = wx (every height): the segment crossing it hits there.
struct Wall {
    float wx;
    RayResult operator()(const float *s, const float *e, float *f) const {
        if ((s[0] - wx) * (e[0] - wx) >= 0) return CLEAR;
        *f = (wx - s[0]) / (e[0] - s[0]);
        return HIT;
    }
};

// A round pillar (every height) of radius pr at (px, py).
struct Pillar {
    float px, py, pr;
    RayResult operator()(const float *s, const float *e, float *f) const {
        float dx = e[0] - s[0], dy = e[1] - s[1], fx = s[0] - px, fy = s[1] - py;
        float a = dx * dx + dy * dy, b = 2 * (fx * dx + fy * dy), c = fx * fx + fy * fy - pr * pr;
        float disc = b * b - 4 * a * c;
        if (a <= 0 || disc < 0) return CLEAR;
        float t = (-b - sqrtf(disc)) / (2 * a);
        if (t < 0 || t > 1) return CLEAR;
        *f = t;
        return HIT;
    }
};

static bool flatGround(float, float, float *z) {
    *z = 0;
    return true;
}

static int needed(const std::vector<uint8_t> &n) {
    int k = 0;
    for (uint8_t x : n) k += x;
    return k;
}

static void checkWall() {
    // R 20: K = ceil(2 pi 20 / 2.5) = 51. Wall at x = 5: r = 5 / cos t where it is nearer.
    losradii::Params p{20, ringmodel::losAutoRays(20), 2, 2};
    CHECK(p.K == 51);
    losradii::Radii rd;
    losradii::Counts c;
    auto need = losradii::neededDirs(p.K, 0, losradii::TAU);
    CHECK(needed(need) == p.K);
    CHECK(losradii::compute(rd, p, 0, 0, 0, need, Wall{5}, flatGround, &c));
    int cut = 0;
    for (int j = 0; j < p.K; j++) {
        float t = losradii::dirAngle(j, p.K), ct = cosf(t);
        float want = ct > 0 && 5 / ct < 20 ? 5 / ct : 20;
        if (fabsf(rd.r[j] - want) > 0.01f) printf("  wall: direction %d: %.3f, want %.3f\n", j, rd.r[j], want);
        CHECK(fabsf(rd.r[j] - want) < 0.01f);
        cut += want < 20;
    }
    CHECK(c.cut == cut && cut > 0);
    // One ray per clear direction, two (the confirmation) per cut one, the same for the middles.
    int midsCut = 0;
    for (int j = 0; j < p.K; j++) midsCut += rd.mid[j] >= 0 && rd.mid[j] < 20;
    CHECK(c.rays == p.K + cut + c.mids + midsCut);
    // The wall's ends (where 5 / cos t reaches 20): a jump of more than 3 yards, middles cast.
    CHECK(c.mids >= 2 && c.mids <= p.K / 2);
    // Again: everything known, no ray.
    losradii::Counts c2;
    CHECK(losradii::compute(rd, p, 0, 0, 0, need, Wall{5}, flatGround, &c2));
    CHECK(c2.rays == 0 && c2.dirs == 0 && c2.cachedDirs == p.K);
}

static void checkPillar() {
    // A pillar of 1 yard radius 8 yards ahead: only direction 0 (+-11.6 degrees apart) and the
    // two middles next to it (5.8 degrees, inside the shadow's 7.2) are cut.
    losradii::Params p{12, ringmodel::losAutoRays(12), 2, 2};
    CHECK(p.K == 31);
    losradii::Radii rd;
    losradii::Counts c;
    auto need = losradii::neededDirs(p.K, 0, losradii::TAU);
    Pillar pil{8, 0, 1};
    CHECK(losradii::compute(rd, p, 0, 0, 0, need, pil, flatGround, &c));
    CHECK(fabsf(rd.r[0] - 7) < 0.01f);
    for (int j = 1; j < p.K; j++) CHECK(rd.r[j] == 12);
    CHECK(c.mids == 2 && rd.mid[0] >= 0 && rd.mid[p.K - 1] >= 0);
    float half = PI / (float)p.K; // the middle's angle
    float want = 8 * cosf(half) - sqrtf(1 - 64 * sinf(half) * sinf(half));
    CHECK(fabsf(rd.mid[0] - want) < 0.01f && fabsf(rd.mid[p.K - 1] - want) < 0.01f);
    for (int j = 1; j + 1 < p.K; j++) CHECK(rd.mid[j] == losradii::NONE);
    // The outline: 31 directions and 2 middles; the shadow in the middle, the radius around.
    ringmodel::Outline o = losradii::outline(rd, need, 0, p.R);
    CHECK(o.a.size() == (size_t)p.K + 2);
    CHECK(fabsf(o.at(0) - 7) < 0.01f && fabsf(o.at(2 * PI) - 7) < 0.01f);
    CHECK(fabsf(o.at(1.0f) - 12) < 0.01f && fabsf(o.at(-1.0f) - 12) < 0.01f);
    CHECK(o.at(half / 2) > 7 && o.at(half / 2) < want + 0.01f);
    // Turned: shape angle = world angle - turn.
    ringmodel::Outline t = losradii::outline(rd, need, PI / 2, p.R);
    CHECK(fabsf(t.at(-PI / 2) - 7) < 0.01f && fabsf(t.at(0) - 12) < 0.01f);
    CHECK(t.hash() != o.hash() && losradii::outline(rd, need, 0, p.R).hash() == o.hash());
}

static void checkCutFloor() {
    // The long ray is cut (a floor's edge, steps) and so is the confirmation, while targets
    // within 12 yards are seen: the halvings find 12 from below, within (r0 - 0.5) / 16.
    int casts = 0;
    auto ray = [&](const float *s, const float *e, float *f) -> RayResult {
        casts++;
        float d = hypotf(e[0] - s[0], e[1] - s[1]);
        if (d <= 12) return CLEAR;
        *f = 0.9f;
        return HIT;
    };
    losradii::Params p{20, 24, 2, 2};
    losradii::Radii rd;
    losradii::Counts c;
    std::vector<uint8_t> need(24, 0);
    need[3] = 1;
    CHECK(losradii::compute(rd, p, 100, 50, 10, need, ray, flatGround, &c));
    CHECK(rd.r[3] <= 12 && rd.r[3] > 12 - 17.5f / 16);
    CHECK(c.rays == 2 + losradii::HALVINGS && casts == c.rays);
    for (int j = 0; j < 24; j++)
        if (j != 3) CHECK(rd.r[j] == losradii::UNKNOWN);
}

static void checkHeights() {
    // The segment goes from the eyes to the target standing on the ground: the heights given.
    float sz = 0, ez = 0;
    auto ray = [&](const float *s, const float *e, float *) -> RayResult {
        sz = s[2], ez = e[2];
        return CLEAR;
    };
    auto slope = [](float x, float, float *z) {
        *z = 0.5f * x;
        return true;
    };
    losradii::Params p{10, 24, 2.5f, 1.5f};
    losradii::Radii rd;
    std::vector<uint8_t> need(24, 0);
    need[0] = 1;
    CHECK(losradii::compute(rd, p, 4, 0, 7, need, ray, slope));
    CHECK(fabsf(sz - 9.5f) < 1e-4f && fabsf(ez - (0.5f * 14 + 1.5f)) < 1e-4f);
}

static void checkCone() {
    // A cone of 90 degrees turned to 2 radians: only its directions and one on each side.
    const int K = 36; // 10 degrees apart
    int casts = 0;
    auto ray = [&](const float *, const float *, float *) -> RayResult {
        casts++;
        return CLEAR;
    };
    auto need = losradii::neededDirs(K, 2.0f, PI / 2);
    int n = 0;
    for (int j = 0; j < K; j++) {
        float d = fabsf(remainderf(losradii::dirAngle(j, K) - 2.0f, losradii::TAU));
        bool want = d <= PI / 4 + losradii::TAU / K + 1e-4f;
        CHECK(need[j] == want);
        n += want;
    }
    CHECK(n >= 9 + 2 && n <= 12);
    losradii::Radii rd;
    losradii::Counts c;
    CHECK(losradii::compute(rd, losradii::Params{15, K, 2, 2}, 0, 0, 0, need, ray, flatGround, &c));
    CHECK(casts == n && c.rays == n);
    // The outline covers the sector only.
    ringmodel::Outline o = losradii::outline(rd, need, 2.0f, 15);
    CHECK((int)o.a.size() == n);
    for (float a : o.a) CHECK(fabsf(remainderf(a, losradii::TAU)) <= PI / 4 + losradii::TAU / K + 1e-3f);
    // Wrapping across 0: a cone pointing along +x.
    auto need0 = losradii::neededDirs(K, 0, PI / 2);
    CHECK(need0[0] && need0[1] && need0[K - 1] && !need0[K / 2]);
}

static void checkBudget() {
    // Refused after `allow` rays a frame (and the ground refused on some frames): each
    // frame goes on from what is known, and the result is the uninterrupted one.
    const losradii::Params p{20, 51, 2, 2};
    auto need = losradii::neededDirs(p.K, 0, losradii::TAU);
    losradii::Radii whole;
    CHECK(losradii::compute(whole, p, 0, 0, 0, need, Wall{5}, flatGround));
    losradii::Radii part;
    int allow = 0, frames = 0, total = 0;
    bool groundRefused = false;
    auto ray = [&](const float *s, const float *e, float *f) -> RayResult {
        if (allow <= 0) return REFUSED;
        allow--;
        return Wall{5}(s, e, f);
    };
    auto ground = [&](float, float, float *z) {
        *z = 0;
        return !groundRefused;
    };
    for (;;) {
        frames++;
        allow = 7;
        groundRefused = frames == 3;
        losradii::Counts c;
        bool done = losradii::compute(part, p, 0, 0, 0, need, ray, ground, &c);
        total += c.rays;
        if (done) break;
        CHECK(frames < 100 && total < 200);
        if (frames >= 100) break;
    }
    CHECK(frames > 5);
    for (int j = 0; j < p.K; j++) CHECK(part.r[j] == whole.r[j] && part.mid[j] == whole.mid[j]);
}

static void checkCache() {
    using namespace losradii;
    Key a = makeKey(1, 100.1f, 200.2f, 30.05f, 2.0f, 1.8f, 20, 51, 0x100011);
    Key b = makeKey(1, 100.2f, 200.1f, 30.1f, 2.01f, 1.79f, 20, 51, 0x100011); // the same cell
    CHECK(memcmp(&a, &b, sizeof a) == 0);
    for (Key k : {makeKey(2, 100.1f, 200.2f, 30.05f, 2.0f, 1.8f, 20, 51, 0x100011),
                  makeKey(1, 100.8f, 200.2f, 30.05f, 2.0f, 1.8f, 20, 51, 0x100011),
                  makeKey(1, 100.1f, 200.2f, 30.5f, 2.0f, 1.8f, 20, 51, 0x100011),
                  makeKey(1, 100.1f, 200.2f, 30.05f, 2.2f, 1.8f, 20, 51, 0x100011),
                  makeKey(1, 100.1f, 200.2f, 30.05f, 2.0f, 2.8f, 20, 51, 0x100011),
                  makeKey(1, 100.1f, 200.2f, 30.05f, 2.0f, 1.8f, 21, 51, 0x100011),
                  makeKey(1, 100.1f, 200.2f, 30.05f, 2.0f, 1.8f, 20, 52, 0x100011),
                  makeKey(1, 100.1f, 200.2f, 30.05f, 2.0f, 1.8f, 20, 51, 0x100111)})
        CHECK(memcmp(&a, &k, sizeof a) != 0);
    // LRU: the least recently used goes.
    Cache c;
    c.cap = 4;
    bool found = true;
    for (int i = 0; i < 4; i++) {
        Radii &r = c.get(makeKey(1, (float)i * 10, 0, 0, 2, 2, 10, 24, 1), &found);
        CHECK(!found);
        r.reset(24);
        r.r[0] = (float)i;
    }
    CHECK(c.get(makeKey(1, 0, 0, 0, 2, 2, 10, 24, 1), &found).r[0] == 0 && found); // 0 used again
    c.get(makeKey(1, 99, 0, 0, 2, 2, 10, 24, 1), &found);                           // evicts 10
    CHECK(!found && c.e.size() == 4 && c.stats.evicted == 1);
    CHECK(c.get(makeKey(1, 0, 0, 0, 2, 2, 10, 24, 1), &found).r[0] == 0 && found);
    CHECK(c.get(makeKey(1, 20, 0, 0, 2, 2, 10, 24, 1), &found).r[0] == 2 && found);
    c.get(makeKey(1, 10, 0, 0, 2, 2, 10, 24, 1), &found);
    CHECK(!found);
    // A new map drops everything.
    c.setMap(5);
    CHECK(c.e.empty());
}

static float vertexAngle(const ringmodel::MV &v) { return atan2f(v.y, v.x); }

// The mesh of a circle cut by the wall, laid over flat ground at several facings and
// rotations: no vertex beyond the wall (world axes), the edge going all the way round.
static void checkMesh() {
    using namespace ringmodel;
    for (float facing : {0.0f, 1.0f, 4.0f}) {
        for (char kind : {CIRCLE, CONE}) {
            ShapeSpec s = {};
            s.kind = kind, s.a = 20, s.b = kind == CONE ? 120.0f : 0.0f, s.r = 1, s.fill = 0.25f, s.edge = 0.9f;
            s.rot = kind == CONE ? 30.0f : 0.0f;
            s.fillEnd = -1;
            s.los = true;
            CHECK(shapepath::normalizeSpec(s) && s.losRays == 51 && s.losFlags == LOS_DEFAULT_FLAGS);
            const float turn = facing + s.rot * PI / 180;
            const float span = kind == CONE ? s.b * PI / 180 : losradii::TAU;
            auto need = losradii::neededDirs(s.losRays, turn, span);
            losradii::Radii rd;
            const float wx = 105; // the shape's point at (100, 0): the wall 5 yards to +x
            CHECK(losradii::compute(rd, losradii::Params{s.a, s.losRays, 2, 2}, 100, 0, 0, need, Wall{wx}, flatGround));
            Outline o = losradii::outline(rd, need, turn, s.a);
            float step = drapeStep(shapeExtent(s));
            Mesh flat = shapeMesh(s, step, &o);
            CHECK(!flat.full && flat.v.size() > 100 && flat.v.size() < 20000);
            for (size_t i = 0; i < flat.t.size(); i++) CHECK(flat.t[i] < flat.v.size());
            // Shape space (rot included): within the outline plus the edge band's width.
            const float rc = cosf(s.rot * PI / 180), rs = sinf(s.rot * PI / 180);
            int over = 0;
            for (const MV &v : flat.v) {
                float x = rc * v.x + rs * v.y, y = -rs * v.x + rc * v.y; // undo rot
                float r = hypotf(x, y), lim = o.at(atan2f(y, x));
                if (r > lim + EDGE + 1e-3f) over++;
            }
            CHECK(over == 0);
            // World: nothing beyond the wall.
            auto ground = [](float, float, float, float, float *z) {
                *z = 0;
                return true;
            };
            Mesh m = drapeMesh(flat, step, 100, 0, 0, facing, ground);
            float maxx = -1e9f;
            for (const MV &v : m.v) maxx = fmaxf(maxx, v.x);
            if (maxx > 5.01f) printf("  mesh %c facing %.1f: vertex at x %.3f, beyond the wall\n", kind, facing, maxx);
            CHECK(maxx <= 5.01f);
            if (kind == CIRCLE) {
                // The outer edge (edge alpha) goes all the way round: no gap wider than a direction.
                std::vector<float> angs;
                for (const MV &v : flat.v)
                    if (fabsf(v.u - alphaU(s.edge)) < 1e-6f) angs.push_back(vertexAngle(v));
                std::sort(angs.begin(), angs.end());
                float gap = angs.empty() ? 7 : angs.front() + losradii::TAU - angs.back();
                for (size_t i = 1; i < angs.size(); i++) gap = fmaxf(gap, angs[i] - angs[i - 1]);
                CHECK(gap < losradii::TAU / (float)s.losRays + 1e-3f);
                // The parts beyond the wall's reach keep the full radius.
                CHECK(fabsf(o.at(PI - turn) - 20) < 1e-3f);
            }
            // Same outline, same key; another one (the wall further), another key.
            uint64_t k1 = heightKey(m) ^ o.hash();
            losradii::Radii rd2;
            losradii::compute(rd2, losradii::Params{s.a, s.losRays, 2, 2}, 100, 0, 0, need, Wall{wx + 3}, flatGround);
            Outline o2 = losradii::outline(rd2, need, turn, s.a);
            Mesh m2 = drapeMesh(shapeMesh(s, step, &o2), step, 100, 0, 0, facing, ground);
            CHECK((heightKey(m2) ^ o2.hash()) != k1);
            CHECK((heightKey(drapeMesh(shapeMesh(s, step, &o), step, 100, 0, 0, facing, ground)) ^ o.hash()) == k1);
        }
    }
    // Without an outline (or an empty one) the mesh is exactly the old one.
    ShapeSpec s = {};
    s.kind = CIRCLE, s.a = 12, s.r = 1, s.fill = 0.3f, s.edge = 0.9f, s.fillEnd = -1;
    Mesh a = shapeMesh(s, 1.0f), b = shapeMesh(s, 1.0f, nullptr);
    Outline empty;
    Mesh c = shapeMesh(s, 1.0f, &empty);
    CHECK(a.v.size() == b.v.size() && a.v.size() == c.v.size() && a.t == c.t);
    CHECK(memcmp(a.v.data(), c.v.data(), a.v.size() * sizeof(MV)) == 0);
    // A mob against the wall (r below the band's width): the band narrows, nothing beyond.
    {
        ShapeSpec w = s;
        w.los = true, w.fill = 0, w.dash = 1, w.dashGap = 1;
        CHECK(shapepath::normalizeSpec(w));
        auto need = losradii::neededDirs(w.losRays, 0, losradii::TAU);
        losradii::Radii rd;
        losradii::compute(rd, losradii::Params{w.a, w.losRays, 2, 2}, 0, 0, 0, need, Wall{0.3f}, flatGround);
        Outline o = losradii::outline(rd, need, 0, w.a);
        Mesh m = shapeMesh(w, 1.0f, &o);
        float maxx = -1e9f;
        for (const MV &v : m.v) maxx = fmaxf(maxx, v.x);
        CHECK(maxx <= 0.31f && m.v.size() > 0);
    }
}

static void checkZCut() {
    using namespace ringmodel;
    // A slope z = 0.5 x around a point at z 0: ground more than 3 yards away above or below
    // (|x| > 6) gets alpha 0, the rest keeps its alpha.
    ShapeSpec s = {};
    s.kind = CIRCLE, s.a = 10, s.r = 1, s.fill = 0.4f, s.edge = 0.9f, s.fillEnd = -1, s.zCut = 3;
    CHECK(shapepath::normalizeSpec(s) && s.zCut == 3);
    float step = drapeStep(shapeExtent(s));
    auto slope = [](float x, float, float top, float bottom, float *z) {
        *z = 0.5f * x;
        return *z <= top && *z >= bottom;
    };
    Mesh m = drapeMesh(shapeMesh(s, step), step, 0, 0, 0, 0, slope);
    Mesh before = m;
    int n = applyZCut(m, s.zCut);
    CHECK(n > 0 && n < (int)m.v.size());
    for (size_t i = 0; i < m.v.size(); i++) {
        bool out = fabsf(before.v[i].z - DRAPE_LIFT) > 3;
        CHECK(out ? m.v[i].u == alphaU(0) : m.v[i].u == before.v[i].u);
        if (fabsf(m.v[i].x) < 5.5f) CHECK(!out);
        if (fabsf(m.v[i].x) > 6.5f) CHECK(out);
    }
    CHECK(heightKey(m) == heightKey(before)); // the heights decide, as for a fit
    CHECK(applyZCut(m, 0) == 0);
}

static void checkPaths() {
    using namespace ringmodel;
    using namespace shapepath;
    char path[160];
    // Without los and zCut: the path of before (and every los field 0).
    ShapeSpec s = {};
    s.kind = CIRCLE, s.a = 18, s.r = 1, s.g = 0.5f, s.fill = 0.25f, s.edge = 0.9f, s.fillEnd = -1;
    s.losRays = 40, s.losFrom = 3, s.losTo = 2, s.losFlags = 0x100111; // ignored without los
    CHECK(normalizeSpec(s));
    CHECK(s.losRays == 0 && s.losFrom == 0 && s.losTo == 0 && s.losFlags == 0 && !s.los);
    shapePath(path, sizeof path, s);
    CHECK(strcmp(path, "Spells\\DPRingS_C_18_0_0_FF8000_40E6.m2") == 0);
    // With them: suffixes, and back.
    struct Case {
        char kind;
        float a, b, rot;
        int rays;
        float from, to;
        uint32_t flags;
        float zcut;
        bool top;
        const char *want;
    } cases[] = {
        {CIRCLE, 20, 0, 0, 0, 0, 1.8f, 0, 0, false, "Spells\\DPRingS_C_20_0_0_FF8000_40E6_L51_0_1.8_100011.m2"},
        {CONE, 15, 180, 180, 0, 0, 0, 0x100111, 4.5f, false,
         "Spells\\DPRingS_K_15_180_0_FF8000_40E6_R180_L38_0_0_100111_Z4.5.m2"},
        {CONE, 5, 90, 0, 0, 2.54f, 0, 0, 0, true, "Spells\\DPRingS_K_5_90_0_FF8000_40E6_L24_2.5_0_100011_T.m2"},
        {CIRCLE, 40, 0, 0, 200, 0, 0, 0x40, 0, false, "Spells\\DPRingS_C_40_0_0_FF8000_40E6_L96_0_0_100011.m2"},
        {CIRCLE, 40, 0, 0, 3, 50, 0.01f, 0x101, 0, false, "Spells\\DPRingS_C_40_0_0_FF8000_40E6_L16_30_0.1_101.m2"},
    };
    for (const Case &c : cases) {
        ShapeSpec t = s;
        t.kind = c.kind, t.a = c.a, t.b = c.b, t.rot = c.rot, t.los = true, t.losRays = c.rays, t.losFrom = c.from,
        t.losTo = c.to, t.losFlags = c.flags, t.zCut = c.zcut, t.top = c.top;
        CHECK(normalizeSpec(t));
        shapePath(path, sizeof path, t);
        if (strcmp(path, c.want) != 0) printf("  path %s, want %s\n", path, c.want);
        CHECK(strcmp(path, c.want) == 0);
        ShapeSpec back;
        CHECK(parseShapePath(path + strlen("Spells\\DPRing"), &back) && sameSpec(back, t));
    }
    // zCut alone, on any shape (a rect too).
    ShapeSpec r = s;
    r.kind = RECT, r.a = 10, r.b = 0, r.c = 4, r.zCut = 3.04f;
    CHECK(normalizeSpec(r) && r.zCut == 3.0f);
    shapePath(path, sizeof path, r);
    CHECK(strcmp(path, "Spells\\DPRingS_R_10_0_4_FF8000_40E6_Z3.m2") == 0);
    ShapeSpec back;
    CHECK(parseShapePath(path + strlen("Spells\\DPRing"), &back) && sameSpec(back, r));
    // los on a rect: a bad spec.
    r.los = true;
    CHECK(!normalizeSpec(r));
    // Paths this DLL would not hand out are not ours.
    const char *bad[] = {"S_C_20_0_0_FF8000_40E6_L51_0_1.8.m2", "S_C_20_0_0_FF8000_40E6_L51_0_1.8_100011_.m2",
                         "S_C_20_0_0_FF8000_40E6_L50_0_1.8_100011.m2" /* 50: not what normalize gives... */,
                         "S_C_20_0_0_FF8000_40E6_L51_0_1.8_100111_Z.m2", "S_C_20_0_0_FF8000_40E6_Z0.m2",
                         "S_R_10_0_4_FF8000_40E6_L24_0_0_100011.m2", "S_C_20_0_0_FF8000_40E6_L51_0_1.8_40.m2"};
    int refused = 0;
    for (const char *b : bad) refused += !parseShapePath(b, &back);
    // ...but an explicit losRays of 50 is a valid spec: L50 parses (normalize keeps 16..96).
    CHECK(refused == (int)(sizeof bad / sizeof *bad) - 1);
    CHECK(parseShapePath("S_C_20_0_0_FF8000_40E6_L50_0_1.8_100011.m2", &back) && back.losRays == 50);
}

int main() {
    checkWall();
    checkPillar();
    checkCutFloor();
    checkHeights();
    checkCone();
    checkBudget();
    checkCache();
    checkMesh();
    checkZCut();
    checkPaths();
    if (g_fail) {
        printf("test_losradii: %d failures\n", g_fail);
        return 1;
    }
    printf("test_losradii: ok\n");
    return 0;
}
