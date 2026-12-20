// 1.2: a spell icon melted in a ground shape (ringmodel::addIcon, shapepath's icon part,
// iconblp_core.h). No game calls.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <random>

#include "../src/modules/iconblp_core.h"
#include "../src/modules/shapemerge_core.h"
#include "../src/modules/shapepath_core.h"

using namespace ringmodel;

static int g_fail;
#define CHECK(x) \
    do { \
        if (!(x)) printf("FAIL line %d: %s\n", __LINE__, #x), g_fail++; \
    } while (0)

static float alphaOf(const MV &v) { return (v.u * (float)FILL_W - 0.5f) / (float)(FILL_W - 1); }

static ShapeSpec shape(char kind, float a, float b, float c) {
    ShapeSpec s;
    memset((void *)&s, 0, sizeof s);
    s.kind = kind, s.a = a, s.b = b, s.c = c;
    s.r = 1, s.g = 0.45f, s.bl = 0.1f, s.fill = 0.18f, s.edge = 0.95f, s.fillEnd = -1;
    CHECK(shapepath::normalizeSpec(s));
    return s;
}
static ShapeSpec withIcon(ShapeSpec s, float size = 1, float alpha = 0.6f, float fade = -1) {
    strcpy(s.icon, "Interface\\Icons\\Spell_Shadow_RainOfFire.blp");
    s.iconSize = size, s.iconAlpha = alpha, s.iconFade = fade;
    s.iconR = s.iconG = s.iconB = 1;
    shapepath::normalizeIcon(s);
    return s;
}

// The shape's own part of a mesh: vertices, and triangles as positions.
static void own(const Mesh &m, std::vector<MV> &v, std::vector<MV> &t) {
    v.clear(), t.clear();
    for (const MV &p : m.v)
        if (!iconVertex(p)) v.push_back(p);
    for (uint16_t i : m.t)
        if (!iconVertex(m.v[i])) t.push_back(m.v[i]);
}
static bool same(const std::vector<MV> &a, const std::vector<MV> &b) {
    return a.size() == b.size() && (a.empty() || memcmp(a.data(), b.data(), a.size() * sizeof(MV)) == 0);
}

static uint32_t u32(const std::vector<uint8_t> &f, size_t at) {
    uint32_t v;
    memcpy(&v, &f[at], 4);
    return v;
}
static uint16_t u16(const std::vector<uint8_t> &f, size_t at) { return (uint16_t)(f[at] | f[at + 1] << 8); }
// A model file of a shape: every submesh has triangles, its indices are in its own vertices,
// batches, colours, materials and textures exist. Returns the submeshes, 0 when broken.
static int checkFile(const std::vector<uint8_t> &f, const char *texture, int blend) {
    const uint32_t nv = u32(f, 0x44), verts = u32(f, 0x48);
    CHECK(verts + nv * 48 <= f.size());
    const uint32_t view = u32(f, 0x50), nidx = u32(f, view), idx = u32(f, view + 4), nt = u32(f, view + 8), tris = u32(f, view + 12);
    CHECK(nidx == nv);
    const uint32_t nsub = u32(f, view + 24), sub = u32(f, view + 28), nb = u32(f, view + 32), batch = u32(f, view + 36);
    CHECK(nsub == nb && nsub == u32(f, 0x54) && nsub == u32(f, 0x5C) && nsub == u32(f, 0x84));
    uint32_t v0 = 0, t0 = 0;
    for (uint32_t i = 0; i < nsub; i++) {
        const uint32_t s = sub + 32 * i;
        CHECK(u16(f, s + 4) == v0 && u16(f, s + 8) == t0 && u16(f, s + 10) >= 3 && u16(f, s + 10) % 3 == 0);
        for (uint32_t k = 0; k < u16(f, s + 10); k++) {
            const uint16_t q = u16(f, idx + 2 * u16(f, tris + 2 * (t0 + k)));
            if (q < v0 || q >= v0 + u16(f, s + 6)) { CHECK(!"index out of its submesh"); return 0; }
        }
        v0 += u16(f, s + 6), t0 += u16(f, s + 10);
        const uint32_t b = batch + 24 * i;
        CHECK(u16(f, b + 4) == i && u16(f, b + 10) == i && u16(f, b + 14) == i + 1);
        CHECK(u16(f, b + 16) + u16(f, b + 14) <= u32(f, 0x94) && u16(f, b + 18) + u16(f, b + 14) <= u32(f, 0x9C));
    }
    CHECK(v0 == nv && t0 == nt);
    if (nsub == 2) {
        CHECK(strcmp((const char *)&f[u32(f, u32(f, 0x60) + 16 + 12)], texture) == 0);
        CHECK(u16(f, u32(f, 0x88) + 4 + 2) == blend);
    }
    return (int)nsub;
}

static void testGeometry() {
    for (ShapeSpec s : {shape(CIRCLE, 8, 0, 0), shape(CIRCLE, 30, 0, 0), shape(CIRCLE, 0.5f, 0, 0), shape(CIRCLE, 20, 12, 0),
                        shape(CONE, 14, 60, 0), shape(CONE, 14, 200, 0), shape(CONE, 14, 360, 3), shape(RECT, 16, 0, 6), shape(RECT, 5, 12, 30)})
        for (float size : {0.1f, 0.45f, 1.0f, 3.0f})
            for (float rot : {0.0f, 70.0f}) {
                s.rot = s.kind == CIRCLE ? 0 : rot;
                const float step = drapeStep(shapeExtent(s));
                const ShapeSpec k = withIcon(s, size);
                const Mesh a = shapeMesh(s, step), b = shapeMesh(k, step);
                std::vector<MV> av, at, bv, bt;
                own(a, av, at), own(b, bv, bt);
                CHECK(same(av, bv) && same(at, bt)); // the shape is not touched
                CHECK(av.size() == a.v.size());      // and has no icon vertex of its own
                CHECK(b.fillVerts - a.fillVerts == b.v.size() - a.v.size() && b.fillEnd - a.fillEnd == b.t.size() - a.t.size());
                for (size_t i = b.fillVerts; i < b.v.size(); i++) CHECK(!iconVertex(b.v[i]));
                const float rr = -s.rot * 3.14159265f / 180.0f;
                float top = 0;
                int n = 0;
                for (const MV &v : b.v) {
                    if (!iconVertex(v)) continue;
                    n++;
                    const float al = alphaOf(v);
                    CHECK(al <= k.iconAlpha + 1e-3f && al >= -1e-3f);
                    top = fmaxf(top, al);
                    if (al < 1.0f / 255) continue;
                    const float x = cosf(rr) * v.x - sinf(rr) * v.y, y = sinf(rr) * v.x + cosf(rr) * v.y;
                    CHECK(contourDepth(s.kind, s.a, s.b, s.c, nullptr, x, y) >= 0.29f); // inside the edge line
                    const float ts = b.is[0] * v.x + b.is[1] * v.y + b.is[2], tt = b.it[0] * v.x + b.it[1] * v.y + b.it[2];
                    CHECK(ts > 0.05f && ts < 0.95f && tt > 0.05f && tt < 0.95f); // off the icon's dark border
                }
                if (s.a > 2 && !(size < 1 && (s.kind == CIRCLE ? s.b : s.kind == CONE ? s.c : 0) > 0) && !(n > 0 && top > k.iconAlpha * 0.5f)) printf("%c %g %g %g size %g rot %g: n %d top %g\n", s.kind, s.a, s.b, s.c, size, s.rot, n, top), g_fail++;
                CHECK(checkFile(drapedFile(k, b), k.icon, 2) == (n ? 2 : 1));
                CHECK(checkFile(drapedFile(s, a), "", 2) == 1);
            }
}

// The icon's top (t small) where iconTurn says, its right (s large) to the right of it.
static void testOrientation() {
    for (int turn : {0, 90, 215}) {
        for (int rot : {0, 40}) {
            ShapeSpec s = shape(CONE, 14, 90, 0);
            s.rot = (float)rot;
            s = withIcon(s);
            s.iconTurn = (float)turn;
            const float facing = 0.7f;
            auto ray = [](float, float, float, float, float *z) { return *z = 5, true; };
            const Mesh m = drapeMesh(shapeMesh(s, 1), 1, 100, 200, 5, facing, ray);
            float cx, r;
            iconCircle(s, &cx, &r);
            const float base = facing + (float)rot * 0.0174533f, mx = cosf(base) * cx, my = sinf(base) * cx;
            const float up = base + (float)turn * 0.0174533f;
            auto st = [&](float x, float y, float *a, float *b) {
                *a = m.is[0] * x + m.is[1] * y + m.is[2], *b = m.it[0] * x + m.it[1] * y + m.it[2];
            };
            float a, b;
            st(mx, my, &a, &b);
            CHECK(fabsf(a - 0.5f) < 1e-3f && fabsf(b - 0.5f) < 1e-3f);
            st(mx + cosf(up) * r, my + sinf(up) * r, &a, &b);
            CHECK(fabsf(a - 0.5f) < 1e-3f && fabsf(b - (0.5f - ICON_CROP)) < 1e-3f);
            st(mx + cosf(up - 1.5707963f) * r, my + sinf(up - 1.5707963f) * r, &a, &b);
            CHECK(fabsf(a - (0.5f + ICON_CROP)) < 1e-3f && fabsf(b - 0.5f) < 1e-3f);
        }
    }
}

// On stepped ground (a trunk, a wall) the shape is laid the same with and without an icon.
static void testOutlineOnSteps() {
    std::mt19937 r(5);
    auto U = [&](float a, float b) { return a + (b - a) * (float)(r() % 10000) / 10000; };
    int laid = 0;
    for (int i = 0; i < 600; i++) {
        const int kind = (int)(r() % 3);
        const ShapeSpec s = kind == 0 ? shape(CIRCLE, U(3, 30), 0, 0) : kind == 1 ? shape(CONE, U(3, 30), U(20, 340), 0) : shape(RECT, U(3, 30), U(2, 9), U(4, 20));
        const ShapeSpec k = withIcon(s, U(0.3f, 2));
        const float tx = U(-12, 12), ty = U(-12, 12), tr = U(1, 5), h = U(1, 9), sl = U(0, 0.5f);
        auto ray = [&](float x, float y, float top, float bot, float *z) {
            const float d = hypotf(x - 10 - tx, y - 20 - ty);
            *z = sl * (x - 10) + h * fmaxf(0, fminf(1, (tr + 1.5f - d) / 1.5f));
            return *z <= top && *z >= bot;
        };
        const float st = drapeStep(shapeExtent(s));
        // Half of the circles and cones with a line of sight outline: every radius its own.
        Outline o;
        const bool los = s.kind != RECT && i % 2;
        if (los) {
            o.full = s.a;
            for (int q = 0; q < 24; q++) o.a.push_back(6.2831853f * (float)q / 24), o.r.push_back(r() % 2 ? s.a : U(0.1f, 1) * s.a);
        }
        std::vector<MV> av, at, bv, bt;
        const Mesh flat = shapeMesh(k, st, los ? &o : nullptr);
        for (uint16_t q : flat.t)
            if (iconVertex(flat.v[q])) CHECK(contourDepth(s.kind, s.a, s.b, s.c, los ? &o : nullptr, flat.v[q].x, flat.v[q].y) > -0.01f);
        own(drapeMesh(shapeMesh(s, st, los ? &o : nullptr), st, 10, 20, 0, 1, ray), av, at);
        own(drapeMesh(flat, st, 10, 20, 0, 1, ray), bv, bt);
        laid += same(av, bv) && same(at, bt);
    }
    CHECK(laid == 600);
}

// Merged shapes, and their halo: the icon is cut as the fill, keeps its own alpha, and the file stays right.
static void testMerge() {
    std::mt19937 r(9);
    auto U = [&](float a, float b) { return a + (b - a) * (float)(r() % 10000) / 10000; };
    auto ray = [](float, float, float, float, float *z) { return *z = 0, true; };
    int two = 0, one = 0;
    for (int i = 0; i < 400; i++) {
        ShapeSpec s = shape(CIRCLE, U(3, 20), 0, 0);
        if (i % 2) s.fillEnd = 0.5f, s.fadeIn = U(0.5f, 5);
        s = withIcon(s, U(0.3f, 1.5f));
        const float st = drapeStep(s.a);
        Mesh m = drapeMesh(shapeMesh(s, st), st, 10, 20, 0, 1, ray), uncut = m;
        ShapeSpec q = s;
        const std::vector<shapemerge::Other> o{shapemerge::other(q, 10 + U(0, 2) * s.a, 20, 0, 0, nullptr, r() % 2)};
        shapemerge::applySafe(m, uncut, 10, 20, 0, 0, 1, o, &s, nullptr);
        for (const MV &v : m.v)
            if (iconVertex(v)) CHECK(alphaOf(v) <= s.iconAlpha + 1e-3f);
        (checkFile(drapedFile(s, m), s.icon, 2) == 2 ? two : one)++;
        Mesh kept;
        shapemerge::copyMesh(kept, uncut);
        CHECK(memcmp(kept.is, uncut.is, sizeof kept.is) == 0 && memcmp(kept.it, uncut.it, sizeof kept.it) == 0);
    }
    CHECK(two > 100);
    // All of the icon cut away: the shape alone.
    ShapeSpec s = withIcon(shape(CIRCLE, 8, 0, 0));
    Mesh m = shapeMesh(s, 1);
    std::vector<uint16_t> t;
    for (size_t i = 0; i < m.t.size(); i += 3)
        if (!iconVertex(m.v[m.t[i]])) t.insert(t.end(), &m.t[i], &m.t[i] + 3);
    m.t = t;
    CHECK(checkFile(drapedFile(s, m), s.icon, 2) == 1);
    // An icon alone (no fill, no edge): still two submeshes with triangles.
    s.fill = s.edge = 0, s.iconAdd = true;
    CHECK(checkFile(drapedFile(s, shapeMesh(s, 1)), s.icon, 4) == 2);
    CHECK(fileSafe(shapeMesh(s, 1)));
}

// A mesh near the limit of the 16-bit indices loses its icon, not its shape.
static void testFull() {
    ShapeSpec s = withIcon(shape(CIRCLE, 30, 0, 0));
    Mesh m;
    m.v.resize(65000, MV{0, 0, 0, 0, 0.5f});
    m.t.assign(3, 64999);
    m.fillVerts = 65000, m.fillEnd = 3;
    addIcon(m, s, 1, nullptr);
    CHECK(m.v.size() == 65000 && m.t.size() == 3 && !m.full);
}

static void testSpec() {
    const float nan = NAN;
    char key[40];
    const ShapeSpec plain = shape(CIRCLE, 8, 0, 0);
    shapepath::iconKey(key, sizeof key, plain);
    CHECK(key[0] == 0);
    ShapeSpec s = plain;
    shapepath::normalizeIcon(s);
    CHECK(memcmp(&s, &plain, sizeof s) == 0);
    s = withIcon(plain, 1, 0); // nothing to see: the shape alone
    CHECK(memcmp(&s, &plain, sizeof s) == 0);
    s = withIcon(plain, 1, nan);
    CHECK(memcmp(&s, &plain, sizeof s) == 0);
    s = withIcon(plain);
    CHECK(fabsf(s.iconFade - 2.4f) < 1e-4f); // 30% of its radius
    s = withIcon(plain, nan, 5, nan);
    CHECK(s.iconSize == 0.1f && s.iconAlpha == 1 && s.iconFade == 0.1f);
    s = withIcon(plain, INFINITY, 0.5f, INFINITY);
    CHECK(s.iconSize == 3 && s.iconFade == shapepath::MAX_SIZE);
    s.iconRotation = INFINITY, s.iconTurn = nan;
    shapepath::normalizeIcon(s);
    CHECK(s.iconRotation == 0 && s.iconTurn == 0);
    s.iconRotation = -90;
    shapepath::normalizeIcon(s);
    CHECK(s.iconRotation == 270);
    // Each icon field changes the key; the texture's case does not.
    char k0[40];
    const ShapeSpec base = withIcon(plain);
    shapepath::iconKey(k0, sizeof k0, base);
    CHECK(strlen(k0) == 18);
    for (int i = 0; i < 7; i++) {
        ShapeSpec q = base;
        if (i == 0) q.iconSize = 0.5f;
        if (i == 1) q.iconAlpha = 0.5f;
        if (i == 2) q.iconFade = 1;
        if (i == 3) q.iconTurn = 10;
        if (i == 4) q.iconG = 0;
        if (i == 5) q.iconAdd = true;
        if (i == 6) q.icon[0] = 'x';
        shapepath::iconKey(key, sizeof key, q);
        CHECK(strcmp(key, k0) != 0);
    }
    s = base, s.icon[0] = 'i';
    shapepath::iconKey(key, sizeof key, s);
    CHECK(strcmp(key, k0) == 0);

    // Facing the camera: south of the shape (x is north), on a shape drawn turned by 90 degrees.
    s = base, s.iconFace = true;
    CHECK(shapepath::faceTurn(s, 10, 0, 0) == 0 && shapepath::faceTurn(s, 0, 10, 0) == 90);
    CHECK(shapepath::faceTurn(s, 10, 0, 1.5707963f) == 270);
    s.iconRotation = 30;
    CHECK(shapepath::faceTurn(s, 10, 0, 0) == 30 && shapepath::faceTurn(s, 0, 0, 1) == 30 && shapepath::faceTurn(s, nan, 0, 1) == 30);
    s = withIcon(shape(CONE, 14, 60, 0)), s.rot = 45;
    CHECK(shapepath::faceTurn(s, 10, 0, 0) == 315);
    // An update keeps the icon as it is until the camera has gone round enough.
    ShapeSpec was = base, now = base;
    was.iconFace = now.iconFace = true, was.iconTurn = 355, now.iconTurn = 5;
    CHECK(shapepath::keepsTurn(was, now));
    now.iconTurn = 20;
    CHECK(!shapepath::keepsTurn(was, now));
    now.iconTurn = 5, now.iconRotation = 5;
    CHECK(!shapepath::keepsTurn(was, now));
    now.iconRotation = 0, now.iconFace = false;
    CHECK(!shapepath::keepsTurn(was, now) && !shapepath::keepsTurn(plain, now));
}

// A w x h BLP2 with one mipmap.
static std::vector<uint8_t> blp(int kind, int bits, int type, uint32_t w, uint32_t h, const std::vector<uint8_t> &data) {
    std::vector<uint8_t> f(1172, 0);
    auto put = [&](size_t at, uint32_t v) { memcpy(&f[at], &v, 4); };
    memcpy(&f[0], "BLP2", 4);
    put(4, 1), f[8] = (uint8_t)kind, f[9] = (uint8_t)bits, f[10] = (uint8_t)type;
    put(12, w), put(16, h), put(20, 1172), put(84, (uint32_t)data.size());
    for (uint32_t i = 0; i < 256; i++) put(148 + 4 * i, i * 0x010101u);
    f.insert(f.end(), data.begin(), data.end());
    return f;
}
static void testGrey() {
    uint32_t w, h;
    std::vector<uint8_t> px(64);
    for (int i = 0; i < 64; i++) px[i] = (uint8_t)(i * 4);
    auto lum = [&](const std::vector<uint8_t> &f) { return iconblp::luminance(f.data(), f.size(), &w, &h); };
    std::vector<uint8_t> l = lum(blp(1, 0, 8, 8, 8, px)); // no alpha channel: opaque
    CHECK(l.size() == 64 && l[0] == 0 && abs(l[63] - 252) <= 1);
    std::vector<uint8_t> a8 = px;
    for (int i = 0; i < 64; i++) a8.push_back(i < 32 ? 0 : 255);
    l = lum(blp(1, 8, 8, 8, 8, a8));
    CHECK(l.size() == 64 && l[31] == 0 && l[32] > 100);
    std::vector<uint8_t> a1 = px;
    for (int i = 0; i < 8; i++) a1.push_back(i < 4 ? 0 : 0xFF);
    l = lum(blp(1, 1, 8, 8, 8, a1));
    CHECK(l.size() == 64 && l[31] == 0 && l[32] > 100);
    CHECK(lum(blp(1, 8, 8, 8, 8, px)).empty()); // its alpha is missing
    // DXT: white blocks; DXT1 (and no alpha), DXT3 with alpha 0 in the first texel, DXT5 the same.
    std::vector<uint8_t> b1, b3, b5;
    for (int i = 0; i < 4; i++) {
        const uint8_t white[8] = {0xFF, 0xFF, 0, 0, 0, 0, 0, 0};
        const uint8_t a3[8] = {0xF0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF}, a5[8] = {255, 0, 1, 0, 0, 0, 0, 0};
        b1.insert(b1.end(), white, white + 8);
        b3.insert(b3.end(), a3, a3 + 8), b3.insert(b3.end(), white, white + 8);
        b5.insert(b5.end(), a5, a5 + 8), b5.insert(b5.end(), white, white + 8);
    }
    l = lum(blp(2, 0, 0, 8, 8, b1));
    CHECK(l.size() == 64 && l[0] == 255);
    l = lum(blp(2, 8, 1, 8, 8, b3));
    CHECK(l.size() == 64 && l[0] == 0 && l[1] == 255);
    l = lum(blp(2, 8, 7, 8, 8, b5));
    CHECK(l.size() == 64 && l[0] == 0 && l[1] == 255);
    // The copy reads as a texture of the same size, black to white, down to 1 x 1.
    const std::vector<uint8_t> g = iconblp::greyCopy(blp(1, 0, 8, 8, 8, px).data(), 1172 + 64);
    l = lum(g);
    CHECK(w == 8 && h == 8 && l.size() == 64 && l[0] == 0 && l[63] >= 254);
    CHECK(g.size() == 1172 + 2 * (64 + 16 + 4 + 1));
    // Broken files: no copy, no read outside (any cut, any header).
    const std::vector<uint8_t> whole = blp(2, 8, 7, 8, 8, b5);
    for (size_t n = 0; n < whole.size(); n++) {
        const std::vector<uint8_t> cut(whole.begin(), whole.begin() + (ptrdiff_t)n);
        CHECK(iconblp::greyCopy(cut.data(), cut.size()).empty());
    }
    std::mt19937 r(3);
    for (int i = 0; i < 20000; i++) {
        std::vector<uint8_t> f = blp(1 + (int)(r() % 2), (int)(r() % 9), (int)(r() % 9), 8, 8, r() % 2 ? b5 : a8);
        for (int k = 0; k < 4; k++) f[4 + r() % 144] = (uint8_t)r();
        iconblp::greyCopy(f.data(), f.size());
    }
    CHECK(iconblp::greyCopy(nullptr, 0).empty());
}

int main() {
    testGeometry();
    testOrientation();
    testOutlineOnSteps();
    testMerge();
    testFull();
    testSpec();
    testGrey();
    if (g_fail) return printf("test_shapeicon: %d failures\n", g_fail), 1;
    printf("test_shapeicon: all passed\n");
    return 0;
}
