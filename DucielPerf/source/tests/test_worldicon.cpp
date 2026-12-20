// Spell icons in the world (src/modules/worldicon_core.h): the model file is complete and
// built as the client's own billboards, the spec is cleaned up, the same icon has the same
// file, the height, the smoothing and the duration.
//   test_worldicon [outdir]   also writes two icons there
#include <limits.h>
#undef NAME_MAX // a macro of Linux's limits.h, a constant of ours
#include "../src/modules/worldicon_core.h"

#include <float.h>

static int g_fail;
#define CHECK(c)                                                \
    do {                                                        \
        if (!(c)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            g_fail++;                                           \
        }                                                       \
    } while (0)

using namespace worldicon;
using Bytes = std::vector<uint8_t>;

template <typename T> static T get(const Bytes &d, uint32_t at) {
    T v = {};
    if (at + sizeof v <= d.size()) memcpy(&v, &d[at], sizeof v);
    else CHECK(!"read past the end");
    return v;
}
static bool inside(const Bytes &d, uint32_t hdr, uint32_t elem) {
    const uint32_t n = get<uint32_t>(d, hdr), o = get<uint32_t>(d, hdr + 4);
    return n == 0 || (uint64_t)o + (uint64_t)n * elem <= d.size();
}
static bool near(float a, float b, float e = 1e-4f) { return fabsf(a - b) <= e; }

static Spec icon(float size, float alpha, float bob, bool top) {
    Spec s = defaults();
    strcpy(s.texture, "Interface\\Icons\\Spell_Fire_FlameBolt.blp");
    s.size = size, s.alpha = alpha, s.bob = bob, s.top = top;
    CHECK(normalize(s));
    return s;
}

static void checkModel(const Spec &s) {
    const Bytes m = iconModel(s);
    CHECK(get<uint32_t>(m, 0) == 0x3032444D && get<uint32_t>(m, 4) == 0x100);
    const struct { uint32_t hdr, elem; } arrays[] = {
        {0x08, 1}, {0x14, 4}, {0x1C, 68}, {0x24, 2}, {0x2C, 4}, {0x34, 108}, {0x3C, 2}, {0x44, 48}, {0x4C, 44}, {0x54, 56},
        {0x5C, 16}, {0x64, 28}, {0x7C, 2}, {0x84, 4}, {0x8C, 2}, {0x94, 2}, {0x9C, 2}, {0xA4, 2}, {0xAC, 2}};
    for (auto &a : arrays) CHECK(inside(m, a.hdr, a.elem));

    // Two bones: the one that moves up and down, then its child, the billboard.
    CHECK(get<uint32_t>(m, 0x34) == 2);
    const uint32_t b0 = get<uint32_t>(m, 0x38), b1 = b0 + 108;
    CHECK(get<int16_t>(m, b0 + 8) == -1 && get<int16_t>(m, b1 + 8) == 0);
    CHECK(get<uint32_t>(m, b1 + 4) == 0x8);
    CHECK(near(get<float>(m, b1 + 104), s.size / 2) && near(get<float>(m, b0 + 104), s.size / 2));
    for (int t = 0; t < 3; t++) CHECK(get<uint32_t>(m, b1 + 12 + 28 * t + 12) == 0); // the billboard itself: no track
    if (s.bob > 0) {
        CHECK(get<uint32_t>(m, b0 + 4) == 0x200);
        CHECK(get<uint32_t>(m, 0x14) == 1 && get<uint32_t>(m, get<uint32_t>(m, 0x18)) == FLOAT_PERIOD_MS);
        CHECK(get<int16_t>(m, b0 + 12 + 2) == 0); // on global sequence 0
        CHECK(inside(m, b0 + 12 + 12, 4) && inside(m, b0 + 12 + 20, 12));
        const uint32_t n = get<uint32_t>(m, b0 + 24), ts = get<uint32_t>(m, b0 + 28), v = get<uint32_t>(m, b0 + 36);
        CHECK(n == (uint32_t)FLOAT_KEYS && get<uint32_t>(m, b0 + 32) == n);
        CHECK(get<uint32_t>(m, ts) == 0 && get<uint32_t>(m, ts + 4 * (n - 1)) == FLOAT_PERIOD_MS);
        float lo = 1e9f, hi = -1e9f;
        for (uint32_t i = 0; i < n; i++) {
            if (i) CHECK(get<uint32_t>(m, ts + 4 * i) > get<uint32_t>(m, ts + 4 * i - 4));
            CHECK(get<float>(m, v + 12 * i) == 0 && get<float>(m, v + 12 * i + 4) == 0);
            lo = fminf(lo, get<float>(m, v + 12 * i + 8)), hi = fmaxf(hi, get<float>(m, v + 12 * i + 8));
        }
        CHECK(near(lo, 0) && near(hi, s.bob));                                          // never under its height
        CHECK(near(get<float>(m, v + 8), get<float>(m, v + 12 * (n - 1) + 8), 1e-3f)); // no jump
    } else {
        CHECK(get<uint32_t>(m, 0x14) == 0 && get<uint32_t>(m, b0 + 4) == 0 && get<uint32_t>(m, b0 + 24) == 0);
    }

    // The square: across x, from the origin up, all on the billboard, two triangles.
    const uint32_t verts = get<uint32_t>(m, 0x48), view = get<uint32_t>(m, 0x50);
    CHECK(get<uint32_t>(m, 0x44) == 4);
    for (uint32_t i = 0; i < 4; i++) {
        const uint32_t v = verts + 48 * i;
        const float y = get<float>(m, v + 4), z = get<float>(m, v + 8);
        CHECK(get<float>(m, v) == 0 && near(fabsf(y), s.size / 2) && (z == 0 || near(z, s.size)));
        CHECK(get<uint8_t>(m, v + 12) == 255 && get<uint8_t>(m, v + 16) == 1 && get<float>(m, v + 20) == 1);
        CHECK(get<float>(m, v + 32) == (y < 0 ? 0.0f : 1.0f)); // not mirrored: as Raid_UI_FX_*.m2
        CHECK(get<float>(m, v + 36) == (z > 0 ? 0.0f : 1.0f)); // the texture's top is up
    }
    CHECK(inside(m, view, 2) && inside(m, view + 8, 2) && inside(m, view + 16, 4) && inside(m, view + 24, 32) && inside(m, view + 32, 24));
    const uint32_t nt = get<uint32_t>(m, view + 8), tris = get<uint32_t>(m, view + 12);
    CHECK(nt == 6);
    for (uint32_t i = 0; i < nt; i++) CHECK(get<uint16_t>(m, tris + 2 * i) < 4);
    const uint32_t lookup = get<uint32_t>(m, 0x90);
    CHECK(get<uint16_t>(m, lookup) == 1); // the submesh's only bone: the billboard

    // Never culled while a part of it can be on the screen.
    const float half = s.size / 2, r = half * 1.4142f;
    CHECK(get<float>(m, 0xB4) <= -r + 1e-3f && get<float>(m, 0xB8) <= -r + 1e-3f && get<float>(m, 0xBC) <= half - r + 1e-3f);
    CHECK(get<float>(m, 0xC0) >= r - 1e-3f && get<float>(m, 0xC4) >= r - 1e-3f && get<float>(m, 0xC8) >= half + r + s.bob - 1e-3f);

    const uint32_t tex = get<uint32_t>(m, 0x60), len = get<uint32_t>(m, tex + 8), name = get<uint32_t>(m, tex + 12);
    CHECK(name + len <= m.size() && strcmp((const char *)&m[name], s.texture) == 0);
}

int main(int argc, char **argv) {
    checkModel(icon(1, 1, 0, false));
    checkModel(icon(1, 1, 0.25f, false));
    checkModel(icon(MIN_SIZE, 0, 0, true));
    checkModel(icon(MAX_SIZE, 0.5f, MAX_FLOAT, true));

    // The spec: clamped, rounded, refused when not finite.
    Spec s = icon(1000, 7, -3, false);
    CHECK(s.size == MAX_SIZE && s.alpha == 1 && s.bob == 0 && isnan(s.height));
    s.size = -5, s.alpha = -1, s.bob = 99, s.height = 1e6f;
    CHECK(normalize(s) && s.size == MIN_SIZE && s.alpha == 0 && s.bob == MAX_FLOAT && s.height == MAX_HEIGHT);
    for (float bad : {(float)NAN, (float)INFINITY, (float)-INFINITY}) {
        Spec a = icon(1, 1, 0, false), b = a, c = a;
        a.size = bad, b.alpha = bad, c.bob = bad;
        CHECK(!normalize(a) && !normalize(b) && !normalize(c));
    }
    s = defaults();
    s.height = INFINITY;
    CHECK(!normalize(s));

    // Textures: what is tried, in which order.
    char p[TEXTURE_MAX];
    CHECK(texturePath("Interface/Icons/X", 0, p, sizeof p) && !strcmp(p, "Interface\\Icons\\X.blp"));
    CHECK(texturePath("Interface\\Icons\\X", 1, p, sizeof p) && !strcmp(p, "Interface\\Icons\\X.tga"));
    CHECK(texturePath("A\\X.BLP", 0, p, sizeof p) && !strcmp(p, "A\\X.blp"));
    CHECK(texturePath("A\\X.tga", 0, p, sizeof p) && !strcmp(p, "A\\X.tga"));
    CHECK(texturePath("A\\X.tga", 1, p, sizeof p) && !strcmp(p, "A\\X.blp"));
    CHECK(texturePath("A\\X.v2", 0, p, sizeof p) && !strcmp(p, "A\\X.v2.blp"));
    CHECK(!texturePath("A", 2, p, sizeof p) && !texturePath("", 0, p, sizeof p) && !texturePath(".blp", 0, p, sizeof p));
    CHECK(!texturePath(nullptr, 0, p, sizeof p));
    char longp[300];
    memset(longp, 'a', sizeof longp);
    longp[TEXTURE_MAX - 5] = 0; // 123 characters + ".blp" + the end = 128
    CHECK(texturePath(longp, 0, p, sizeof p) && strlen(p) == TEXTURE_MAX - 1);
    longp[TEXTURE_MAX - 5] = 'a', longp[TEXTURE_MAX - 4] = 0;
    CHECK(!texturePath(longp, 0, p, sizeof p));

    // The file's name: made from everything in the file, and only that.
    char a[96], b[96];
    const Spec base = icon(1, 1, 0.25f, false);
    filePath(a, sizeof a, base);
    CHECK(strlen(a) < 64 && !strncmp(a, PREFIX, strlen(PREFIX)) && !strcmp(a + strlen(a) - 3, ".m2"));
    auto differs = [&](const Spec &x) {
        filePath(b, sizeof b, x);
        return strcmp(a, b) != 0;
    };
    CHECK(differs(icon(1.01f, 1, 0.25f, false)) && differs(icon(1, 0.99f, 0.25f, false)));
    CHECK(differs(icon(1, 1, 0.26f, false)) && differs(icon(1, 1, 0.25f, true)));
    s = base;
    strcpy(s.texture, "Interface\\Icons\\Spell_Fire_FlameBolu.blp");
    CHECK(differs(s) && !sameFile(s, base));
    strcpy(s.texture, "INTERFACE\\icons\\Spell_Fire_FlameBolt.blp");
    CHECK(!differs(s));
    s = base;
    s.height = 4, s.untilDeath = true;
    CHECK(!differs(s) && sameFile(s, base));

    // The height: the default of each anchor, the name's room, an explicit height.
    CHECK(bottom(base, POINT, 30) == DEFAULT_HEIGHT_POINT && bottom(base, OBJECT, 30) == DEFAULT_HEIGHT_OVER);
    CHECK(near(bottom(base, UNIT, 20), DEFAULT_HEIGHT_OVER + 20 * NAME_PER_YARD));
    CHECK(bottom(base, UNIT, 0) == DEFAULT_HEIGHT_OVER && bottom(base, UNIT, NAN) == DEFAULT_HEIGHT_OVER);
    CHECK(near(bottom(base, UNIT, 1e6f), DEFAULT_HEIGHT_OVER + NAME_MAX));
    CHECK(bottom(s, POINT, 30) == 4 && bottom(s, OBJECT, 30) == 4 && near(bottom(s, UNIT, 10), 4 + 10 * NAME_PER_YARD));

    // The name's point, followed.
    Follow f = {};
    const float rest[3] = {0, 0, 2}, live[3] = {0.5f, 0, 3}, next[3] = {0.5f, 0, 4};
    f.set(rest, 1000, false);
    CHECK(f.state == 1 && f.z == 2);
    f.set(live, 1010, true); // the client's: at once
    CHECK(f.state == 2 && f.z == 3 && f.x == 0.5f);
    f.set(next, 1010, true);
    CHECK(f.z == 3);
    f.set(next, 1210, true); // one time constant later: 63% of the way
    CHECK(near(f.z, 3.632f, 0.01f));
    f.set(rest, 1220, false); // not drawn any more: it does not fall back
    CHECK(f.state == 2 && near(f.z, 3.632f, 0.01f));
    f = Follow{};
    f.set(rest, 0xFFFFFFF0u, true);
    f.set(next, 0x40, true); // GetTickCount goes round
    CHECK(f.z > 2.5f && f.z < 3.1f);

    const float nan3[3] = {0, 0, NAN}, far3[3] = {0, 70, 1}, high3[3] = {0, 0, 400};
    CHECK(sane(rest) && !sane(nan3) && !sane(far3) && !sane(high3));

    // Duration.
    CHECK(expiry(0, 5) == 0 && expiry(-1, 5) == 0 && expiry(NAN, 5) == 0 && !expired(0, 0xFFFFFFFFu));
    CHECK(expiry(2.5f, 1000) == 3500 && !expired(3500, 3499) && expired(3500, 3500));
    CHECK(expiry(1e30f, 0) == (uint32_t)(MAX_SECONDS * 1000) && expiry(0.0001f, 0) != 0);
    const uint32_t round = expiry(10, 0xFFFFFFF0u);
    CHECK(round && !expired(round, 0xFFFFFFFFu) && !expired(round, 5) && expired(round, round + 1));

    if (argc > 1)
        for (float bob : {0.0f, 0.25f}) {
            const Bytes m = iconModel(icon(1, 1, bob, false));
            char out[512];
            snprintf(out, sizeof out, "%s/icon_%s.m2", argv[1], bob > 0 ? "float" : "still");
            if (FILE *fp = fopen(out, "wb")) fwrite(m.data(), 1, m.size(), fp), fclose(fp);
        }
    printf(g_fail ? "FAILED (%d)\n" : "world icons: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
