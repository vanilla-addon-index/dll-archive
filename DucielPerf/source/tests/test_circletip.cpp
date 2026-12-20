// The selection circle with a tip (circletip_core.h). No game calls. With arguments (the game's
// UnitSelectTexture.blp, a file to write): writes the texture there, to look at.
#include <stdio.h>

#include "../src/modules/circletip_core.h"
#include "../src/modules/iconblp_core.h"

using namespace circletip;

static int g_fail;
#define CHECK(x) \
    do { \
        if (!(x)) printf("FAIL line %d: %s\n", __LINE__, #x), g_fail++; \
    } while (0)

static float line(float t) { return 0.35f * ramp(-110, 0, t) * (t < 12 ? 1.0f : 0.0f) + 0.95f * expf(-t * t / 8); }

int main(int argc, char **argv) {
    // A crescent drawn with a known profile gives it back; another texture is refused.
    std::vector<uint8_t> a(65536);
    for (int y = 0; y < 256; y++)
        for (int x = 0; x < 256; x++) {
            const float u = x - 127.5f, v = y - 127.5f, r = sqrtf(u * u + v * v);
            a[y * 256 + x] = (uint8_t)(255 * clamp01(line(r - LINE) * crescent(v / r)));
        }
    Profile p = profile(a, 256, 256);
    CHECK(p.ok);
    for (float t : {-60.0f, -20.0f, -6.0f, 0.0f, 6.0f}) CHECK(fabsf(p.at(t) - line(t)) < 0.12f);
    CHECK(p.at(40) == 0);
    CHECK(!profile(std::vector<uint8_t>(65536), 256, 256).ok);
    CHECK(!profile(a, 128, 128).ok);
    CHECK(!profile(std::vector<uint8_t>(), 0, 0).ok); // no file

    if (argc > 2) {
        FILE *f = fopen(argv[1], "rb");
        std::vector<uint8_t> d(1 << 20);
        d.resize(f ? fread(d.data(), 1, d.size(), f) : 0);
        if (f) fclose(f);
        uint32_t w = 0, h = 0;
        const std::vector<uint8_t> l = iconblp::luminance(d.data(), d.size(), &w, &h);
        p = profile(l, w, h);
        CHECK(p.ok);
        const std::vector<uint8_t> b = texture(p);
        if (FILE *o = fopen(argv[2], "wb")) fwrite(b.data(), 1, b.size(), o), fclose(o);
    }

    CHECK(strength(p, 0, TIP_APEX - 8) > 0.5f); // the tip
    CHECK(strength(p, 0, TIP_APEX + 16) == 0);
    CHECK(strength(p, 0, -LINE) == 0); // the crescent's gap: behind
    CHECK(strength(p, LINE, 0) > 0.3f && strength(p, LINE, 0) == strength(p, -LINE, 0));
    CHECK(triangle(0, 100) < 0 && triangle(0, 160) > 9 && triangle(60, 90) > 0 && triangle(0, 70) > 7);
    // Away from the tip it is the game's circle.
    for (float deg : {-60.0f, -20.0f, 0.0f, 20.0f})
        for (float r : {60.0f, 100.0f, 113.0f, 118.0f}) {
            const float s = sinf(deg * 3.14159265f / 180), c = cosf(deg * 3.14159265f / 180);
            CHECK(fabsf(strength(p, r * c, r * s) - clamp01(p.at(r - LINE) * crescent(s))) < 0.001f);
        }

    // The file: header, empty edge, each texel the strength at its centre.
    const std::vector<uint8_t> b = texture(p);
    const uint32_t n = TEXELS, o = iconblp::u32(&b[20]) + n * n;
    CHECK(iconblp::u32(&b[84]) == 2 * n * n);
    CHECK(iconblp::u32(&b[12]) == n && iconblp::u32(&b[16]) == n);
    uint32_t at = 1172, side = n;
    for (int level = 0; level < 16; level++, side /= 2) { // every level, none of them full
        CHECK(iconblp::u32(&b[20 + 4 * level]) == (side ? at : 0) && iconblp::u32(&b[84 + 4 * level]) == 2 * side * side);
        at += 2 * side * side;
        uint32_t sum = 0;
        for (uint32_t i = 0; i < side * side; i++) sum += b[at - side * side + i];
        CHECK(sum <= 80 * side * side);
        if (side >= 8) CHECK(sum > 8 * side * side); // nor empty
    }
    CHECK(at == b.size());
    bool edge = false, any = false, same = true;
    for (uint32_t i = 0; i < n; i++) edge |= b[o + i] || b[o + i * n] || b[o + n * n - 1 - i] || b[o + i * n + n - 1];
    for (uint32_t y = 1; y + 1 < n; y++)
        for (uint32_t x = 1; x + 1 < n; x++) {
            const float step = 2 * HALF * EXTENT / n;
            const float s = strength(p, (x + 0.5f - n / 2.0f) * step, (y + 0.5f - n / 2.0f) * step);
            any |= b[o + y * n + x] > 200;
            same &= b[o + y * n + x] == (uint8_t)(255 * s + 0.5f);
        }
    CHECK(!edge && any && same);
    printf(g_fail ? "test_circletip: %d FAILED\n" : "test_circletip: ok\n", g_fail);
    return g_fail != 0;
}
