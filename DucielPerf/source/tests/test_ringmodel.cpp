// Checks the generated ring M2/BLP (src/modules/ringmodel.h) are self-consistent:
// every header array lies inside the file, triangles index real vertices, the
// vertices sit on the requested radius, and the BLP mip chain is complete.
//   test_ringmodel [outdir]   also writes DPRing_18_FF2014E6.m2 and DPRing.blp there
#include <stdio.h>

#include "../src/modules/groundcache_core.h"
#include "../src/modules/ringmodel.h"
#include "../src/modules/shapepath_core.h"

static int g_fail;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
            g_fail++;                                                  \
        }                                                              \
    } while (0)

template <typename T> static T get(const std::vector<uint8_t> &d, uint32_t at) {
    T v;
    memcpy(&v, &d[at], sizeof v);
    return v;
}

static void checkArray(const std::vector<uint8_t> &d, uint32_t hdr, uint32_t elem, const char *name) {
    uint32_t n = get<uint32_t>(d, hdr), o = get<uint32_t>(d, hdr + 4);
    if (n == 0) return;
    if (!((uint64_t)o + (uint64_t)n * elem <= d.size())) printf("  array %s out of bounds\n", name);
    CHECK((uint64_t)o + (uint64_t)n * elem <= d.size());
}

static void checkModel(float radius, float back = -1) {
    std::vector<uint8_t> m = back < 0 ? ringmodel::ringModel(radius, {1, 0.12f, 0.08f, 0.9f})
                                      : ringmodel::dRingModel(radius, back, {1, 0.12f, 0.08f, 0.9f});
    CHECK(get<uint32_t>(m, 0) == 0x3032444D && get<uint32_t>(m, 4) == 0x100);
    struct {
        uint32_t hdr, elem;
        const char *name;
    } arrays[] = {
        {0x08, 1, "name"},        {0x1C, 68, "animations"}, {0x24, 2, "anim lookup"},  {0x2C, 4, "playable"},
        {0x34, 108, "bones"},     {0x3C, 2, "key bones"},   {0x44, 48, "vertices"},    {0x4C, 44, "views"},
        {0x54, 56, "colors"},     {0x5C, 16, "textures"},   {0x64, 28, "transparency"}, {0x7C, 2, "tex replace"},
        {0x84, 4, "materials"},   {0x8C, 2, "bone lookup"}, {0x94, 2, "tex lookup"},   {0x9C, 2, "tex units"},
        {0xA4, 2, "transp lookup"}, {0xAC, 2, "uv anim lookup"},
    };
    for (auto &a : arrays) checkArray(m, a.hdr, a.elem, a.name);

    uint32_t nv = get<uint32_t>(m, 0x44), verts = get<uint32_t>(m, 0x48);
    uint32_t view = get<uint32_t>(m, 0x50);
    checkArray(m, view + 0, 2, "view indices");
    checkArray(m, view + 8, 2, "view triangles");
    checkArray(m, view + 16, 4, "view properties");
    checkArray(m, view + 24, 32, "view submeshes");
    checkArray(m, view + 32, 24, "view batches");
    CHECK(get<uint32_t>(m, view) == nv);
    uint32_t nt = get<uint32_t>(m, view + 8), tris = get<uint32_t>(m, view + 12);
    CHECK(nt % 3 == 0);
    for (uint32_t i = 0; i < nt; i++) CHECK(get<uint16_t>(m, tris + 2 * i) < nv);

    float maxr = 0;
    for (uint32_t i = 0; i < nv; i++) {
        float x = get<float>(m, verts + 48 * i), y = get<float>(m, verts + 48 * i + 4);
        float r = sqrtf(x * x + y * y);
        if (r > maxr) maxr = r;
        if (back >= 0 && x < -0.01f) CHECK(r <= back + 0.01f); // behind: within the back radius
    }
    CHECK(fabsf(maxr - radius) < 0.01f);

    // Color and transparency tracks: one key each, inside the file.
    uint32_t col = get<uint32_t>(m, 0x58);
    for (uint32_t t : {col, col + 28, get<uint32_t>(m, 0x68)}) {
        CHECK(get<int16_t>(m, t + 2) == -1);
        checkArray(m, t + 12, 4, "track timestamps");
        checkArray(m, t + 20, 2, "track values");
        CHECK(get<uint32_t>(m, t + 12) == 1 && get<uint32_t>(m, t + 20) == 1);
    }
    uint32_t tex = get<uint32_t>(m, 0x60);
    uint32_t plen = get<uint32_t>(m, tex + 8), pofs = get<uint32_t>(m, tex + 12);
    CHECK(plen == strlen(ringmodel::TEXTURE_PATH) + 1 && m[pofs + plen - 1] == 0);
    CHECK(strcmp((const char *)&m[pofs], ringmodel::TEXTURE_PATH) == 0);
}

static void checkTexture() {
    std::vector<uint8_t> t = ringmodel::ringTexture();
    CHECK(memcmp(t.data(), "BLP2", 4) == 0);
    uint32_t w = get<uint32_t>(t, 12), h = get<uint32_t>(t, 16);
    int levels = 0;
    for (int i = 0; i < 16; i++) {
        uint32_t o = get<uint32_t>(t, 20 + 4 * i), s = get<uint32_t>(t, 84 + 4 * i);
        if (!o) break;
        CHECK(s == 2 * w * h && o + s <= t.size());
        levels++;
        if (w == 1 && h == 1) break;
        if (w > 1) w /= 2;
        if (h > 1) h /= 2;
    }
    CHECK(w == 1 && h == 1 && levels == 7);
}

// --- Filled and draped shapes ------------------------------------------------------------

struct Verts {
    std::vector<ringmodel::MV> v;
};

// Structure checks shared with rings; returns the vertices.
static Verts checkShapeFile(const std::vector<uint8_t> &m) {
    CHECK(get<uint32_t>(m, 0) == 0x3032444D && get<uint32_t>(m, 4) == 0x100);
    for (uint32_t hdr : {0x08u, 0x1Cu, 0x44u, 0x4Cu, 0x54u, 0x5Cu, 0x64u, 0x84u})
        checkArray(m, hdr, hdr == 0x44 ? 48 : 1, "array");
    uint32_t nv = get<uint32_t>(m, 0x44), verts = get<uint32_t>(m, 0x48), view = get<uint32_t>(m, 0x50);
    checkArray(m, 0x44, 48, "vertices");
    checkArray(m, view + 8, 2, "view triangles");
    uint32_t nt = get<uint32_t>(m, view + 8), tris = get<uint32_t>(m, view + 12);
    CHECK(nv > 0 && nt > 0 && nt % 3 == 0);
    for (uint32_t i = 0; i < nt; i++) CHECK(get<uint16_t>(m, tris + 2 * i) < nv);
    uint32_t tex = get<uint32_t>(m, 0x60);
    CHECK(strcmp((const char *)&m[get<uint32_t>(m, tex + 12)], ringmodel::FILL_TEXTURE_PATH) == 0);
    Verts out;
    float zmin = 1e9f, zmax = -1e9f;
    for (uint32_t i = 0; i < nv; i++) {
        uint32_t o = verts + 48 * i;
        ringmodel::MV p = {get<float>(m, o), get<float>(m, o + 4), get<float>(m, o + 8), get<float>(m, o + 32),
                           get<float>(m, o + 36)};
        CHECK(p.u >= 0 && p.u <= 1 && p.v >= 0 && p.v <= 1);
        zmin = fminf(zmin, p.z), zmax = fmaxf(zmax, p.z);
        out.v.push_back(p);
    }
    // The bounding box covers the vertices (or the model is culled too early).
    CHECK(get<float>(m, 0xB4 + 8) <= zmin + 1e-4f && get<float>(m, 0xC0 + 8) >= zmax - 1e-4f);
    return out;
}

static ringmodel::ShapeSpec spec(char kind, float a, float b, float c, float fill = 0.25f, float edge = 0.9f) {
    return {kind, a, b, c, 1, 0.5f, 0, fill, edge};
}

static void checkFilled() {
    using namespace ringmodel;
    for (float r : {0.5f, 5.0f, 18.0f, 100.0f})
        for (float inner : {0.0f, r / 2}) {
            Verts v = checkShapeFile(filledModel(spec(CIRCLE, r, inner, 0)));
            float lo = 1e9f, hi = 0;
            for (auto &p : v.v) {
                float d = sqrtf(p.x * p.x + p.y * p.y);
                lo = fminf(lo, d), hi = fmaxf(hi, d);
            }
            if (fabsf(hi - r) >= 0.01f || fabsf(lo - inner) >= 0.01f) printf("  r %g inner %g: lo %g hi %g\n", r, inner, lo, hi);
            CHECK(fabsf(hi - r) < 0.01f);
            CHECK(fabsf(lo - inner) < 0.01f);
        }
    for (float ang : {30.0f, 90.0f, 180.0f, 359.0f}) {
        Verts v = checkShapeFile(filledModel(spec(CONE, 20, ang, 2)));
        for (auto &p : v.v) {
            float d = sqrtf(p.x * p.x + p.y * p.y), a = atan2f(p.y, p.x) * 180.0f / 3.14159265f;
            CHECK(d <= 20.01f);
            if (d > 0.5f) CHECK(fabsf(a) <= ang / 2 + 0.01f);
        }
    }
    Verts v = checkShapeFile(filledModel(spec(RECT, 30, 5, 8)));
    for (auto &p : v.v) CHECK(p.x >= -5.01f && p.x <= 30.01f && fabsf(p.y) <= 4.01f);
    // Rotation turns the shape around its origin: a cone at 180 points along -x,
    // a rect at 90 lies along +y.
    {
        ringmodel::ShapeSpec s = spec(CONE, 30, 90, 0);
        s.rot = 180;
        Verts c = checkShapeFile(filledModel(s));
        float sx = 0, sy = 0;
        for (auto &p : c.v) {
            sx += p.x, sy += p.y;
            if (sqrtf(p.x * p.x + p.y * p.y) > 0.5f) CHECK(p.x < 0.01f); // the 90-degree cone stays behind
        }
        CHECK(sx < 0 && fabsf(sy) < fabsf(sx) * 0.01f);
        s = spec(RECT, 30, 5, 8);
        s.rot = 90;
        Verts r = checkShapeFile(filledModel(s));
        for (auto &p : r.v) CHECK(p.y >= -5.01f && p.y <= 30.01f && fabsf(p.x) <= 4.01f);
        // Same spec with rotation 0 gives the unturned file.
        s.rot = 0;
        CHECK(filledModel(s) == filledModel(spec(RECT, 30, 5, 8)));
    }
    // Outline only (fill 0) and fill only (edge 0) still make a mesh.
    checkShapeFile(filledModel(spec(CIRCLE, 10, 0, 0, 0, 0.9f)));
    checkShapeFile(filledModel(spec(RECT, 10, 0, 3, 0.3f, 0)));

    std::vector<uint8_t> t = fillTexture();
    CHECK(memcmp(t.data(), "BLP2", 4) == 0);
    uint32_t o = get<uint32_t>(t, 20), n = FILL_W * 4;
    CHECK(t[o + n] == 0 && t[o + n + FILL_W - 1] == 255);
    for (uint32_t x = 1; x < FILL_W; x++) CHECK(t[o + n + x] >= t[o + n + x - 1]);
    // alphaU lands on the texel with that alpha.
    for (float a : {0.0f, 0.25f, 1.0f}) {
        uint32_t x = (uint32_t)(alphaU(a) * FILL_W);
        CHECK(abs((int)t[o + n + x] - (int)(a * 255 + 0.5f)) <= 3);
    }
}

// A fake world: surfaces at heights given by fn(x, y) (several per point); the ray
// returns the highest one between bottom and top, like a downward ray.
template <typename F> struct World {
    F surfaces;
    int calls = 0;
    bool operator()(float x, float y, float top, float bottom, float *z) {
        calls++;
        float best = -1e9f;
        for (float s : surfaces(x, y))
            if (s <= top && s >= bottom && s > best) best = s;
        if (best == -1e9f) return false;
        *z = best;
        return true;
    }
};
template <typename F> static World<F> world(F f) { return World<F>{f}; }

static void checkDraped() {
    using namespace ringmodel;
    const float L = DRAPE_LIFT;
    int rays, misses;
    // Flat ground at 10, centre given at the ground.
    {
        auto w = world([](float, float) { return std::vector<float>{10.0f}; });
        DrapeHeights h = {};
        Verts v = checkShapeFile(drapedModel(spec(CIRCLE, 10, 0, 0), 500, 300, 10, 0, w, &rays, &misses, &h));
        for (auto &p : v.v) CHECK(fabsf(p.z - L) < 1e-3f);
        CHECK(misses == 0 && rays > 0 && rays <= GRID_MAX * GRID_MAX);
        // 0.9.30: heights for the log, in world z.
        CHECK(fabsf(h.centre - 10) < 1e-3f && fabsf(h.lo - (10 + L)) < 1e-3f && fabsf(h.hi - (10 + L)) < 1e-3f);
    }
    // Given z 3 yards above the floor (a spell area placed high): the shape still lies on the floor.
    {
        auto w = world([](float, float) { return std::vector<float>{10.0f}; });
        DrapeHeights h = {};
        drapedModel(spec(CIRCLE, 10, 0, 0), 0, 0, 13, 0, w, nullptr, nullptr, &h);
        CHECK(fabsf(h.centre - 10) < 1e-3f && fabsf(h.lo - (10 + L)) < 1e-3f && fabsf(h.hi - (10 + L)) < 1e-3f);
    }
    // A slope z = 0.5 x, shape turned: heights follow the world x of each vertex.
    for (float facing : {0.0f, 1.0f, 2.5f}) {
        auto w = world([](float x, float) { return std::vector<float>{0.5f * x}; });
        Verts v = checkShapeFile(drapedModel(spec(CONE, 12, 90, 0), 100, 0, 50, facing, w));
        for (auto &p : v.v) CHECK(fabsf(p.z - (0.5f * p.x + L)) < 0.02f);
        // Facing is baked in: the cone's axis points along `facing`.
        float sx = 0, sy = 0;
        for (auto &p : v.v) sx += p.x, sy += p.y;
        float a = atan2f(sy, sx), d = fabsf(a - (facing > 3.14159f ? facing - 6.2831853f : facing));
        CHECK(d < 0.05f);
    }
    // Rotation adds to the facing when draped: axis along facing + rotation, heights still right.
    for (float facing : {0.0f, 1.0f}) {
        auto w = world([](float x, float) { return std::vector<float>{0.5f * x}; });
        ringmodel::ShapeSpec s = spec(CONE, 12, 90, 0);
        s.rot = 180;
        Verts v = checkShapeFile(drapedModel(s, 100, 0, 50, facing, w));
        for (auto &p : v.v) CHECK(fabsf(p.z - (0.5f * p.x + L)) < 0.02f);
        float sx = 0, sy = 0;
        for (auto &p : v.v) sx += p.x, sy += p.y;
        float want = facing + 3.14159265f, a = atan2f(sy, sx);
        float d = fabsf(remainderf(a - want, 6.2831853f));
        CHECK(d < 0.05f);
    }
    // An upper floor 6 yards up everywhere: the shape stays on the lower floor.
    {
        auto w = world([](float, float) { return std::vector<float>{0.0f, 6.0f}; });
        Verts v = checkShapeFile(drapedModel(spec(CIRCLE, 18, 0, 0), 0, 0, 0, 0, w));
        for (auto &p : v.v) CHECK(fabsf(p.z - L) < 1e-3f);
    }
    // A 1-yard step up beyond x = 3 is followed.
    {
        auto w = world([](float x, float) { return std::vector<float>{x > 3 ? 1.0f : 0.0f}; });
        Verts v = checkShapeFile(drapedModel(spec(RECT, 10, 0, 4), 0, 0, 0, 0, w));
        for (auto &p : v.v) {
            if (p.x > 4.5f) CHECK(fabsf(p.z - (1 + L)) < 1e-3f);
            if (p.x < 1.5f) CHECK(fabsf(p.z - L) < 1e-3f);
        }
    }
    // No ground under half of it: those samples keep the neighbour's height.
    {
        auto w = world([](float x, float) { return x < 0 ? std::vector<float>{2.0f} : std::vector<float>{}; });
        Verts v = checkShapeFile(drapedModel(spec(CIRCLE, 6, 0, 0), 0, 0, 2, 0, w, &rays, &misses));
        CHECK(misses > 0 && misses < rays);
        for (auto &p : v.v) CHECK(fabsf(p.z - L) < 1e-3f);
    }
    // 0.9.60: a canal 8 yards below the street across the shape: the shape goes on flat
    // over it (it used to drop into it: a curtain, visible with onTop).
    {
        auto w = world([](float x, float) { return std::vector<float>{x > 3 && x < 6 ? -8.0f : 0.0f}; });
        Verts v = checkShapeFile(drapedModel(spec(CIRCLE, 10, 0, 0), 0, 0, 0, 0, w));
        for (auto &p : v.v) CHECK(fabsf(p.z - L) < 1e-3f);
    }
    // A crate 2.5 yards high (within reach of the ray): not climbed.
    {
        auto w = world([](float x, float y) {
            return x > 2 && x < 3.5f && y > -1 && y < 1 ? std::vector<float>{0.0f, 2.5f} : std::vector<float>{0.0f};
        });
        Verts v = checkShapeFile(drapedModel(spec(CIRCLE, 8, 0, 0), 0, 0, 0, 0, w));
        for (auto &p : v.v) CHECK(fabsf(p.z - L) < 1e-3f);
    }
    // Stairs: 0.5 yard up every yard (a 26-degree slope) are still followed.
    {
        auto w = world([](float x, float) { return std::vector<float>{x > 0 ? floorf(x) * 0.5f : 0.0f}; });
        Verts v = checkShapeFile(drapedModel(spec(RECT, 8, 0, 3), 0, 0, 0, 0, w));
        float top = -1e9f;
        for (auto &p : v.v) top = fmaxf(top, p.z);
        CHECK(top > 3.0f);
    }
    // The largest shapes stay within the ray budget (the grid's, and one a vertex of the
    // edges: 1.1) and the 16-bit index limit.
    for (auto s : {spec(CIRCLE, 100, 0, 0), spec(RECT, 100, 100, 100), spec(CONE, 100, 360, 50)}) {
        auto w = world([](float, float) { return std::vector<float>{0.0f}; });
        Verts v = checkShapeFile(drapedModel(s, 0, 0, 0, 0, w, &rays));
        const Mesh fm = shapeMesh(s, drapeStep(shapeExtent(s)));
        CHECK(rays <= GRID_MAX * GRID_MAX + (int)(fm.v.size() - fm.fillVerts) && v.v.size() < 65535);
    }
}

// The ground cache (groundcache_core.h) answers only what a real ray would answer,
// and a shape fitted again nearby casts rays only for its new cells.
static void checkGroundCache() {
    using namespace ringmodel;
    // Two floors (0 and 6) on a slope, a hole at x in (4, 5), a crate.
    auto surfaces = [](float x, float y) {
        float base = 0.2f * x + 0.1f * y;
        if (x > 4 && x < 5) return std::vector<float>{base + 6.0f};
        if (x > -3 && x < -2 && y > 1 && y < 2) return std::vector<float>{base, base + 2.5f, base + 6.0f};
        return std::vector<float>{base, base + 6.0f};
    };
    // Raw semantics against a real ray.
    {
        auto w = world(surfaces);
        groundcache::Cache c;
        float z1, z2;
        for (float top : {10.0f, 5.0f, 3.0f, 0.5f, -0.5f})
            for (float bottom : {-40.0f, 0.1f, 4.0f}) {
                bool a = c.ray(1, 1, top, bottom, &z1, 100, w), b = w(1, 1, top, bottom, &z2);
                CHECK(a == b && (!a || z1 == z2));
            }
        // The same ray again: no new cast; after AGE_MS: cast again.
        int casts = (int)c.stats.cast;
        c.ray(1, 1, 5.0f, -40.0f, &z1, 200, w);
        CHECK((int)c.stats.cast == casts);
        c.ray(1, 1, 5.0f, -40.0f, &z1, 200 + groundcache::AGE_MS + 1, w);
        CHECK((int)c.stats.cast == casts + 1);
        // A new map drops everything.
        c.setMap(1), c.setMap(2);
        CHECK(c.cells.empty());
    }
    // A fit through the cache is the same file as without it, and costs no ray the second time.
    for (float facing : {0.0f, 0.7f})
        for (auto s : {spec(CIRCLE, 10, 0, 0), spec(CONE, 20, 60, 0), spec(RECT, 15, 2, 5)}) {
            auto w = world(surfaces);
            groundcache::Cache c;
            auto cached = [&](float x, float y, float t, float b, float *z) { return c.ray(x, y, t, b, z, 1000, w); };
            float wx = 16000.3f, wy = -9000.7f, wz = 0.2f * wx + 0.1f * wy; // far from the origin
            std::vector<uint8_t> plain = drapedModel(s, wx, wy, wz, facing, w);
            CHECK(drapedModel(s, wx, wy, wz, facing, cached) == plain);
            uint64_t casts = c.stats.cast;
            int rays = 0;
            CHECK(drapedModel(s, wx, wy, wz, facing, cached, &rays) == plain);
            CHECK(c.stats.cast - casts <= 1 && rays > 100); // the first ray starts from the z given
            // A yard further (a moving unit): the same as uncached, a fraction of the grid's
            // rays cast (1.1: the edges' rays are new at a new spot; models.cpp keeps them in
            // a cache of their own and lays a moving shape without them).
            casts = c.stats.cast;
            float nz = wz + 0.2f;
            const float st = drapeStep(shapeExtent(s));
            int edgeRays = 0;
            std::vector<uint8_t> moved = drapedFile(
                s, drapeMeshEdges(shapeMesh(s, st), st, wx + 1, wy, nz, facing, cached, w, &rays, nullptr, nullptr,
                                  DRAPE_LIFT, &edgeRays));
            CHECK(moved == drapedModel(s, wx + 1, wy, nz, facing, w));
            int cast = (int)(c.stats.cast - casts);
            rays -= edgeRays;
            if (cast * 4 > rays) printf("  kind %c facing %g: %d of %d rays cast after a 1-yard move\n", s.kind, facing, cast, rays);
            CHECK(cast * 4 <= rays);
        }
}

// --- 0.9.64: only the cells the vertices read, short rays, height keys, refused rays ------

static void checkDrapeCost() {
    using namespace ringmodel;
    const float L = DRAPE_LIFT;
    auto slope = [](float x, float y) { return std::vector<float>{0.3f * x - 0.2f * y, 0.3f * x - 0.2f * y + 6.0f}; };
    // A ring without fill (DucielAggro's) on a slope under an upper floor: right heights, and
    // a fraction of the square's rays.
    for (float r : {5.0f, 20.0f, 40.0f}) {
        auto w = world(slope);
        int rays = 0, misses = 0;
        float step = drapeStep(r);
        int side = (int)ceilf(2 * r / step) + 2;
        Verts v = checkShapeFile(drapedModel(spec(CIRCLE, r, 0, 0, 0.0f), 100, 50, 20, 0, w, &rays, &misses));
        for (auto &p : v.v) CHECK(fabsf(p.z - (0.3f * p.x - 0.2f * p.y + L)) < 0.03f);
        const Mesh fm = shapeMesh(spec(CIRCLE, r, 0, 0, 0.0f), step);
        if (r >= 20) CHECK((rays - (int)(fm.v.size() - fm.fillVerts)) * 2 < side * side); // the grid's
        CHECK(misses == 0);
        // A filled one still samples it all.
        int full = 0;
        drapedModel(spec(CIRCLE, r, 0, 0, 0.25f), 100, 50, 20, 0, w, &full);
        CHECK(full > rays);
    }
    // A dashed edge without fill (pieces not joined): every dash still lies on the slope.
    {
        auto w = world(slope);
        ShapeSpec s = spec(CIRCLE, 20, 0, 0, 0.0f);
        s.dash = 1, s.dashGap = 6;
        Verts v = checkShapeFile(drapedModel(s, 0, 0, 0, 0.4f, w));
        for (auto &p : v.v) CHECK(fabsf(p.z - (0.3f * p.x - 0.2f * p.y + L)) < 0.03f);
    }
    // Rays below a sample stop at the edge limit: no ray reaches 40 yards down but the first.
    {
        float lowest = 1e9f;
        int deep = 0;
        auto w = [&](float, float, float top, float bottom, float *z) {
            if (top - bottom > 30) deep++;
            lowest = fminf(lowest, bottom);
            *z = 0;
            return top >= 0 && bottom <= 0;
        };
        drapedModel(spec(CIRCLE, 20, 0, 0, 0.0f), 0, 0, 0, 0, w);
        CHECK(deep == 1 && lowest > -41.0f);
    }
    // heightKey: the same heights whatever the facing (flat ground) or the spot on a uniform
    // slope (facing kept); not the same over a step.
    {
        auto flat = world([](float, float) { return std::vector<float>{3.0f}; });
        auto tilted = world([](float x, float) { return std::vector<float>{0.25f * x}; });
        auto step = world([](float x, float) { return std::vector<float>{x > 2 ? 1.0f : 0.0f}; });
        ShapeSpec s = spec(CONE, 15, 180, 0, 0.0f);
        float st = drapeStep(shapeExtent(s));
        Mesh flatm = shapeMesh(s, st);
        uint64_t a = heightKey(drapeMesh(flatm, st, 10, 10, 3, 0.0f, flat));
        CHECK(a == heightKey(drapeMesh(flatm, st, 11, 10, 3, 1.3f, flat)));
        uint64_t b = heightKey(drapeMesh(flatm, st, 0, 0, 0, 0.5f, tilted));
        CHECK(b == heightKey(drapeMesh(flatm, st, 8, 3, 2, 0.5f, tilted)));
        CHECK(b != a);
        CHECK(heightKey(drapeMesh(flatm, st, 0, 0, 0, 0.0f, step)) != heightKey(drapeMesh(flatm, st, 0, 0, 0, 0.0f, flat)));
        // drapedModel is drapedFile of drapeMesh.
        CHECK(drapedModel(s, 5, 5, 0, 0.3f, tilted) == drapedFile(s, drapeMesh(flatm, st, 5, 5, 0, 0.3f, tilted)));
    }
    // Refused rays (budget spent): not cast, not stored; the fit made later is the same.
    {
        auto w = world(slope);
        groundcache::Cache c;
        uint64_t limit = 50; // rays cast by the end of this "frame"
        bool refused = false;
        auto budget = [&](float x, float y, float t, float b, float *z) {
            return c.ray(x, y, t, b, z, 1000, w, c.stats.cast < limit, &refused);
        };
        ShapeSpec s = spec(CIRCLE, 20, 0, 0, 0.0f);
        drapedModel(s, 0, 0, 0, 0, budget);
        CHECK(refused && c.stats.refused > 0 && c.stats.cast == 50);
        // Next "frames": more rays each, until a fit needs none refused.
        int frames = 0;
        std::vector<uint8_t> done;
        while (frames < 40) {
            frames++, limit += 50, refused = false;
            done = drapedModel(s, 0, 0, 0, 0, budget);
            if (!refused) break;
        }
        CHECK(!refused && done == drapedModel(s, 0, 0, 0, 0, w));
    }
}

// --- 0.9.63: patterns (stripes, dashed edge, fade) and their paths ----------------------

static float alphaOf(float u) { return (u * ringmodel::FILL_W - 0.5f) / (float)(ringmodel::FILL_W - 1); }

static float triArea(const ringmodel::MV &a, const ringmodel::MV &b, const ringmodel::MV &c) {
    return fabsf((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y)) / 2;
}

// A spec as readSpec builds it: pattern fields at their Lua defaults.
static ringmodel::ShapeSpec luaSpec(char kind, float a, float b, float c, float fill = 0.25f) {
    ringmodel::ShapeSpec s = spec(kind, a, b, c, fill);
    s.stripeGap = 0, s.stripeAngle = 45, s.stripeFill = fminf(fill + 0.3f, 1), s.fillEnd = -1;
    return s;
}

static void checkPatterns() {
    using namespace ringmodel;
    using namespace shapepath;
    char path[96], old[96];
    // Defaults unchanged: no pattern field set gives the pre-0.9.63 path and mesh.
    for (ShapeSpec s : {luaSpec(CIRCLE, 18, 0, 0), luaSpec(CONE, 20, 60, 2), luaSpec(RECT, 30, 5, 8)}) {
        ShapeSpec plain = spec(s.kind, s.a, s.b, s.c);
        CHECK(normalizeSpec(s) && normalizeSpec(plain) && sameSpec(s, plain));
        shapePath(path, sizeof path, s);
        snprintf(old, sizeof old, "Spells\\DPRingS_%c_%g_%g_%g_FF8000_40E6.m2", s.kind, (double)s.a, (double)s.b, (double)s.c);
        CHECK(strcmp(path, old) == 0);
        // fillEnd equal to fill is no fade: the same path too.
        ShapeSpec f = s;
        f.fillEnd = f.fill;
        CHECK(normalizeSpec(f) && sameSpec(f, s));
    }
    // Every field round-trips through the path, which fits a model slot (96).
    {
        ShapeSpec big = spec(CONE, 100, 360, 99.5f, 1, 1);
        big.r = big.g = big.bl = 1, big.rot = 359, big.top = true;
        big.stripe = 100, big.stripeGap = 100, big.stripeAngle = 179, big.stripeFill = 1;
        big.dash = 100, big.dashGap = 100, big.fillEnd = 0.5f, big.fadeIn = 100;
        CHECK(normalizeSpec(big));
        shapePath(path, sizeof path, big);
        CHECK(strlen(path) < 90);
        ShapeSpec back;
        CHECK(parseShapePath(path + strlen("Spells\\DPRing"), &back) && sameSpec(back, big));
    }
    for (int i = 0; i < 400; i++) {
        ShapeSpec s = spec("CKR"[i % 3], 1 + (float)(i * 37 % 997) / 10.0f, (float)(i * 13 % 300), (float)(i * 7 % 50) / 3.0f,
                           (float)(i % 11) / 10.0f, (float)(i % 5) / 4.0f);
        s.rot = (float)(i * 29 % 720) - 360, s.top = i % 4 == 0;
        if (i % 2) s.stripe = (float)(i % 23) / 4.0f, s.stripeGap = (float)(i % 17) / 3.0f, s.stripeAngle = (float)(i * 31 % 400) - 200,
                   s.stripeFill = (float)(i % 9) / 8.0f;
        if (i % 3) s.dash = (float)(i % 19) / 5.0f, s.dashGap = (float)(i % 7) / 2.0f;
        s.fillEnd = i % 5 ? (float)(i % 13) / 12.0f : -1;
        s.fadeIn = i % 4 ? (float)(i % 9) * 0.7f : 0;
        CHECK(normalizeSpec(s));
        shapePath(path, sizeof path, s);
        ShapeSpec back;
        bool ok = parseShapePath(path + strlen("Spells\\DPRing"), &back) && sameSpec(back, s);
        if (!ok) printf("  round trip failed: %s\n", path);
        CHECK(ok);
    }
    // A path that is not normalized is not ours.
    {
        ShapeSpec back;
        CHECK(!parseShapePath("S_R_30_5_8_FF8000_40E6_S3_7_200_4C.m2", &back)); // angle past 179
        CHECK(!parseShapePath("S_R_30_5_8_FF8000_40E6_E40.m2", &back));         // fade to the fill itself
        CHECK(parseShapePath("S_R_30_5_8_FF8000_40E6_S3_7_45_4C_D2_2_E00_T.m2", &back) && back.top && back.dash == 2);
        // 1.1 fadeIn: only after a fade, in tenths.
        CHECK(parseShapePath("S_C_20_0_0_FF0000_0080_E80_F1.5.m2", &back) && back.fadeIn == 1.5f);
        CHECK(!parseShapePath("S_C_20_0_0_FF0000_0080_F1.5.m2", &back));     // no fade
        CHECK(!parseShapePath("S_C_20_0_0_FF0000_0080_E80_F1.55.m2", &back)); // not in tenths
    }
    // 1.1: fadeIn without fillEnd (or with fillEnd equal to fill) is no fade: the old path.
    {
        char plain[96];
        ShapeSpec s = luaSpec(CIRCLE, 20, 0, 0, 0), f = s;
        f.fadeIn = 2;
        CHECK(normalizeSpec(s) && normalizeSpec(f) && f.fadeIn == 0 && sameSpec(s, f));
        shapePath(plain, sizeof plain, s), shapePath(path, sizeof path, f);
        CHECK(strcmp(plain, path) == 0);
        f.fillEnd = 0;
        CHECK(normalizeSpec(f) && f.fadeIn == 0);
        f.fillEnd = 0.5f, f.fadeIn = 2;
        CHECK(normalizeSpec(f) && f.fadeIn == 2);
        shapePath(path, sizeof path, f);
        CHECK(strstr(path, "_E80_F2.m2") != nullptr);
        // Without fadeIn, a fading spec's mesh is the one from before (the fade from the point).
        ShapeSpec e = f;
        e.fadeIn = 0;
        CHECK(normalizeSpec(e));
        Mesh me = shapeMesh(e, 1.25f);
        for (const MV &v : me.v)
            if (&v - me.v.data() < (ptrdiff_t)me.fillVerts)
                CHECK(fabsf(alphaOf(v.u) - 0.5f * sqrtf(v.x * v.x + v.y * v.y) / 20) < 0.01f);
    }
    // A turned striped circle keeps its turn in the stripe angle.
    {
        ShapeSpec s = luaSpec(CIRCLE, 10, 0, 0);
        s.stripe = 1, s.stripeGap = 1, s.rot = 30;
        CHECK(normalizeSpec(s) && s.rot == 0 && s.stripeAngle == 75);
    }

    // Deep Breath band as BigWigs draws it: 80 wide, 100 ahead and 30 behind, 3-yard
    // stripes every 10 (gap 7), across.
    for (float fillv : {0.07f, 0.25f}) {
        ShapeSpec s = luaSpec(RECT, 100, 30, 80, fillv);
        s.stripe = 3, s.stripeGap = 7, s.stripeAngle = 0;
        CHECK(normalizeSpec(s));
        Mesh m = shapeMesh(s, 0);
        CHECK(!m.full && m.v.size() < 2000);
        // Each fill triangle is wholly inside or outside a stripe, with that alpha.
        float stripeArea = 0, fillArea = 0;
        for (size_t t = 0; t + 2 < m.t.size(); t += 3) {
            const MV &a = m.v[m.t[t]], &b = m.v[m.t[t + 1]], &c = m.v[m.t[t + 2]];
            if (a.v != 0.5f) continue; // edge band (or the plain fill): not a stripe piece
            float cx = (a.x + b.x + c.x) / 3, al = alphaOf(a.u);
            float f = cx + 1.5f;
            bool in = f - floorf(f / 10) * 10 < 3;
            CHECK(fabsf(al - (in ? s.stripeFill : s.fill)) < 0.01f);
            (in ? stripeArea : fillArea) += triArea(a, b, c);
        }
        // Stripes centred on x = -30, -20 ... 100: 12 whole ones and the halves at both ends.
        float want = 80 * (12 * 3 + 1.5f + 1.5f);
        if (fabsf(stripeArea - want) >= 1) printf("  stripe area %g, want %g\n", (double)stripeArea, (double)want);
        CHECK(fabsf(stripeArea - want) < 1 && fabsf(stripeArea + fillArea - 80 * 130) < 1);
    }
    // A diagonal hatch on a cone: every piece inside the cone, alphas only fill or stripeFill.
    {
        ShapeSpec s = luaSpec(CONE, 45, 120, 0);
        s.stripe = 2, s.stripeGap = 4; // angle 45 by default
        CHECK(normalizeSpec(s));
        Mesh m = shapeMesh(s, 0);
        CHECK(!m.full);
        int stripes = 0;
        for (const MV &v : m.v) {
            float d = sqrtf(v.x * v.x + v.y * v.y), a = atan2f(v.y, v.x) * 180.0f / 3.14159265f;
            CHECK(d <= 45.01f);
            if (d > 0.5f) CHECK(fabsf(a) <= 60.01f);
            if (v.v == 0.5f) {
                float al = alphaOf(v.u);
                CHECK(fabsf(al - s.fill) < 0.01f || fabsf(al - s.stripeFill) < 0.01f);
                stripes += fabsf(al - s.stripeFill) < 0.01f;
            }
        }
        CHECK(stripes > 0);
        auto w = world([](float x, float) { return std::vector<float>{0.3f * x}; }); // draped on a slope
        Verts dv = checkShapeFile(drapedModel(s, 0, 0, 0, 0.7f, w));
        for (auto &p : dv.v) CHECK(fabsf(p.z - (0.3f * p.x + DRAPE_LIFT)) < 0.05f);
    }
    // The vertex budget: a 100-yard draped square with 1-yard stripes still makes a
    // valid file (striped or, past the budget, plain), never a broken one.
    for (float angle : {0.0f, 45.0f}) {
        ShapeSpec s = luaSpec(RECT, 100, 100, 100);
        s.stripe = 1, s.stripeGap = 1, s.stripeAngle = angle, s.dash = 1, s.dashGap = 1;
        CHECK(normalizeSpec(s));
        Mesh m = shapeMesh(s, drapeStep(shapeExtent(s)));
        CHECK(!m.full && m.v.size() <= 65535);
        for (uint16_t t : m.t) CHECK(t < m.v.size());
        auto w = world([](float, float) { return std::vector<float>{0.0f}; });
        checkShapeFile(drapedModel(s, 0, 0, 0, 0, w));
        // Measured: 14712 vertices across, 19373 at 45 degrees: striped, well within.
        int striped = 0;
        for (const MV &v : m.v) striped += fabsf(alphaOf(v.u) - s.stripeFill) < 0.01f;
        CHECK(striped > 0);
    }
    // Something no mesh can hold: falls back to the plain fill, not an empty shape.
    {
        ShapeSpec s = luaSpec(CIRCLE, 100, 0, 0);
        s.stripe = 0.1f, s.stripeGap = 0.1f;
        CHECK(normalizeSpec(s));
        Mesh m = shapeMesh(s, 0);
        CHECK(!m.full && !m.v.empty());
        for (const MV &v : m.v) CHECK(fabsf(alphaOf(v.u) - s.stripeFill) > 0.01f); // no stripe pieces
    }
    // Dashed edge on a 10-yard circle, 2 on 2 off: 16 dashes (62.8 / 4, stretched),
    // and nothing of the edge in the gaps.
    {
        ShapeSpec s = luaSpec(CIRCLE, 10, 0, 0, 0);
        s.dash = 2, s.dashGap = 2;
        CHECK(normalizeSpec(s));
        Mesh m = shapeMesh(s, 0);
        // Each dash is its own band of 3 rows: count the outermost-row starts.
        int lit = 0, dark = 0;
        for (int k = 0; k < 360; k++) {
            float a = (float)k * 3.14159265f / 180.0f, px = 9.8f * cosf(a), py = 9.8f * sinf(a);
            bool on = false;
            for (size_t t = 0; t + 2 < m.t.size() && !on; t += 3) {
                const MV &A = m.v[m.t[t]], &B = m.v[m.t[t + 1]], &C = m.v[m.t[t + 2]];
                float d1 = (px - B.x) * (A.y - B.y) - (A.x - B.x) * (py - B.y);
                float d2 = (px - C.x) * (B.y - C.y) - (B.x - C.x) * (py - C.y);
                float d3 = (px - A.x) * (C.y - A.y) - (C.x - A.x) * (py - A.y);
                on = !((d1 < 0 || d2 < 0 || d3 < 0) && (d1 > 0 || d2 > 0 || d3 > 0));
            }
            (on ? lit : dark)++;
        }
        CHECK(lit > 150 && lit < 210 && dark > 150); // about half of the circle
        ShapeSpec solid = luaSpec(CIRCLE, 10, 0, 0, 0);
        CHECK(normalizeSpec(solid) && filledModel(solid) != filledModel(s));
    }
    // Fade along a rect from 0.4 at the point to 0 at length, flat behind the point.
    {
        ShapeSpec s = luaSpec(RECT, 30, 10, 6, 0.4f);
        s.fillEnd = 0, s.edge = 0;
        CHECK(normalizeSpec(s));
        Mesh m = shapeMesh(s, 0);
        for (const MV &v : m.v) {
            float want = v.x <= 0 ? s.fill : s.fill * (1 - v.x / 30);
            CHECK(fabsf(alphaOf(v.u) - want) < 0.01f);
        }
        // Radial on a circle: 0 at the centre to 0.5 at the radius.
        ShapeSpec c = luaSpec(CIRCLE, 12, 0, 0, 0);
        c.fillEnd = 0.5f, c.edge = 0;
        CHECK(normalizeSpec(c));
        Mesh mc = shapeMesh(c, 0);
        CHECK(!mc.v.empty());
        for (const MV &v : mc.v) CHECK(fabsf(alphaOf(v.u) - c.fillEnd * sqrtf(v.x * v.x + v.y * v.y) / 12) < 0.01f);
    }
}

// 1.1: rocky ground (Molten Core, 11 Dec 2026): bumps between the grid's samples hid the
// edge of rings of 20-23 yards. A rolling floor with 400 random bumps (0.3-1.1 yards high,
// 0.5-1.3 wide, sides at most ~40 degrees): every edge vertex is above the true ground
// (to 0.02 yard); before (the grid's heights only) many were under it. Along the edges'
// triangle sides (between vertices, sampled every 0.1 yard) the part under the ground is
// measured too. Flat ground and a uniform slope: the same meshes as before. spec.lift.
struct Bump {
    float x, y, h, s;
};
static std::vector<Bump> g_bumps;
static float bumpy(float x, float y) {
    float z = 0.08f * x - 0.05f * y + 0.7f * sinf(0.21f * x) * cosf(0.17f * y);
    for (const Bump &b : g_bumps) {
        const float dx = x - b.x, dy = y - b.y, d2 = dx * dx + dy * dy;
        if (d2 < 16 * b.s * b.s) z += b.h * expf(-d2 / (2 * b.s * b.s));
    }
    return z;
}
static void checkBumpyEdges() {
    using namespace ringmodel;
    // Windows' rand() after srand(11), written out: the same ground on Linux (--native).
    uint32_t seed = 11;
    auto rnd = [&seed] {
        seed = seed * 214013 + 2531011;
        return (float)((seed >> 16) & 0x7fff) / 32767.0f;
    };
    for (int i = 0; i < 400; i++) {
        Bump b;
        b.x = -40 + 80 * rnd(), b.y = -40 + 80 * rnd(), b.s = 0.5f + 0.8f * rnd();
        b.h = fminf(0.3f + 0.8f * rnd(), 1.2f * b.s); // sides at most ~40 degrees
        g_bumps.push_back(b);
    }
    auto w = world([](float x, float y) { return std::vector<float>{bumpy(x, y)}; });
    struct Case {
        ShapeSpec s;
        float x, y, facing;
    };
    std::vector<Case> cases;
    for (float r : {8.0f, 20.0f, 23.0f}) cases.push_back({spec(CIRCLE, r, 0, 0, 0.0f), 1.3f, -2.1f, 0});
    cases.push_back({spec(CIRCLE, 23, 0, 0, 0.2f), -3.7f, 4.4f, 0}); // filled: its edges
    cases.push_back({spec(CONE, 20, 90, 0, 0.2f), 2.2f, 0.6f, 0.8f});
    ShapeSpec dashed = spec(CIRCLE, 21, 0, 0, 0.0f);
    dashed.dash = 2, dashed.dashGap = 1;
    cases.push_back({dashed, -1.0f, -1.0f, 0.3f});
    for (const Case &c : cases) {
        const float st = drapeStep(shapeExtent(c.s)), cz = bumpy(c.x, c.y);
        int under[2] = {0, 0}, verts = 0, rays[2] = {0, 0}, edgeRays = 0;
        double sideUnder[2] = {0, 0}, sideLen = 0;
        float worst[2] = {0, 0};
        for (int edges = 0; edges < 2; edges++) {
            Mesh m = drapeMeshEdges(shapeMesh(c.s, st), st, c.x, c.y, cz, c.facing, w, w, &rays[edges], nullptr,
                                    nullptr, DRAPE_LIFT, &edgeRays, edges != 0);
            for (size_t i = m.fillVerts; i < m.v.size(); i++) {
                const MV &v = m.v[i];
                const float below = bumpy(c.x + v.x, c.y + v.y) + 0.02f - (cz + v.z);
                if (below > 0) under[edges]++, worst[edges] = fmaxf(worst[edges], below);
                verts += edges;
            }
            for (size_t t = m.fillEnd; t + 2 < m.t.size(); t += 3)
                for (int k = 0; k < 3; k++) {
                    const MV &a = m.v[m.t[t + k]], &b = m.v[m.t[t + (k + 1) % 3]];
                    const float len = hypotf(b.x - a.x, b.y - a.y);
                    const int n = (int)ceilf(len / 0.1f);
                    for (int j = 0; j < n; j++) {
                        const float f = (j + 0.5f) / (float)n, x = a.x + (b.x - a.x) * f, y = a.y + (b.y - a.y) * f;
                        if (cz + a.z + (b.z - a.z) * f < bumpy(c.x + x, c.y + y)) sideUnder[edges] += len / n;
                        if (edges) sideLen += len / n;
                    }
                }
        }
        printf("  bumpy %c %g fill %g: edge vertices under the ground %d -> %d of %d (worst %.2f -> %.2f yd); "
               "edge sides under it %.1f%% -> %.1f%%; rays %d -> %d (+%d)\n",
               c.s.kind, (double)c.s.a, (double)c.s.fill, under[0], under[1], verts, (double)worst[0],
               (double)worst[1], 100 * sideUnder[0] / sideLen, 100 * sideUnder[1] / sideLen, rays[0], rays[1],
               edgeRays);
        CHECK(under[0] > 0);  // the bug: the grid's heights alone
        CHECK(under[1] == 0); // every edge vertex above the ground
        CHECK(sideUnder[1] < sideUnder[0] * 0.5);
    }
    // Flat ground, a uniform slope: the same mesh as the grid's alone (the same files).
    for (int slope = 0; slope < 2; slope++) {
        auto p = world([slope](float x, float y) { return std::vector<float>{slope ? 0.3f * x - 0.2f * y : 2.0f}; });
        for (float facing : {0.0f, 0.6f}) {
            ShapeSpec s = spec(CIRCLE, 23, 0, 0, 0.0f);
            const float st = drapeStep(23);
            Mesh a = drapeMeshEdges(shapeMesh(s, st), st, 10.3f, -4.2f, slope ? 0.3f * 10.3f + 0.2f * 4.2f : 2.0f,
                                    facing, p, p, nullptr, nullptr, nullptr, DRAPE_LIFT, nullptr, false);
            Mesh b = drapeMeshEdges(shapeMesh(s, st), st, 10.3f, -4.2f, slope ? 0.3f * 10.3f + 0.2f * 4.2f : 2.0f,
                                    facing, p, p);
            CHECK(heightKey(a) == heightKey(b) && drapedFile(s, a) == drapedFile(s, b));
        }
    }
    // spec.lift: in the path (not the default), parsed back, the heights above the ground.
    {
        ShapeSpec s = spec(CIRCLE, 10, 0, 0, 0.0f);
        s.lift = 0.2f;
        CHECK(shapepath::normalizeSpec(s) && s.lift == 0); // the default: the old path
        s.lift = 0.53f;
        CHECK(shapepath::normalizeSpec(s) && s.lift == 0.5f);
        char path[200];
        shapepath::shapePath(path, sizeof path, s);
        CHECK(strstr(path, "_H0.5") != nullptr);
        ShapeSpec back;
        CHECK(shapepath::parseShapePath(path + strlen("Spells\\DPRing"), &back) && back.lift == 0.5f);
        s.lift = 99;
        CHECK(shapepath::normalizeSpec(s) && s.lift == LIFT_MAX);
        auto flat = world([](float, float) { return std::vector<float>{0.0f}; });
        s.lift = 0.5f, s.zCut = 0.3f;
        Mesh m = drapeMesh(shapeMesh(s, drapeStep(10)), drapeStep(10), 0, 0, 0, 0, flat, nullptr, nullptr, nullptr,
                           liftOf(s));
        for (const MV &v : m.v) CHECK(fabsf(v.z - 0.5f) < 1e-4f);
        CHECK(applyZCut(m, s.zCut) == 0); // zCut measures from the ground, not the lifted vertex
    }
}

int main(int argc, char **argv) {
    checkFilled();
    checkDraped();
    checkGroundCache();
    checkDrapeCost();
    checkBumpyEdges();
    checkPatterns();
    for (float r : {0.5f, 5.0f, 18.0f, 18.5f, 43.0f, 100.0f}) checkModel(r);
    for (float f : {1.5f, 9.2f, 18.0f}) for (float bk : {0.0f, 0.5f, f - 9.0f, f}) if (bk >= 0) checkModel(f, bk);
    checkTexture();
    if (argc > 1) {
        char p[512];
        snprintf(p, sizeof p, "%s/DPRing_18_FF2014E6.m2", argv[1]);
        std::vector<uint8_t> m = ringmodel::ringModel(18, {1, 0.125f, 0.078f, 0.9f});
        if (FILE *f = fopen(p, "wb")) fwrite(m.data(), 1, m.size(), f), fclose(f);
        snprintf(p, sizeof p, "%s/DPRing.blp", argv[1]);
        std::vector<uint8_t> t = ringmodel::ringTexture();
        if (FILE *f = fopen(p, "wb")) fwrite(t.data(), 1, t.size(), f), fclose(f);
    }
    printf(g_fail ? "test_ringmodel: %d failure(s)\n" : "test_ringmodel: ok\n", g_fail);
    return g_fail ? 1 : 0;
}
