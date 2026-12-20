// The target's facing in the game's selection circle (setting circle_facing, docs/facing-marks.md):
// the texture of the circle with a tip. No game calls; tests/test_circletip.cpp.
//
// The client draws the circle under the target as one decal of Textures\UnitSelectTexture.blp:
// white, the shape in its alpha, added to the ground in the reaction's colour. The texture is a
// crescent: alpha = profile(distance to the line) * (0.4 + 0.6 sin a), clipped at 255, a = 90
// degrees at the bottom of the image, the side the client turns to the camera. The circle here
// has that same profile, read from the game's file, so line, glow and fade are its own.
//
// Units: texels of the game's texture, 128 = its decal's half side. The tip points to +y (down).
#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <vector>

namespace circletip {

constexpr float HALF = 128, LINE = 113; // the game's decal: its half side, the line's radius
constexpr float EXTENT = 1.3f;          // this decal's half side, in times the game's: room for the tip
constexpr uint32_t TEXELS = 512;
constexpr float TIP_HALF = 56, TIP_BASE = 78, TIP_APEX = 150; // the tip: a triangle

inline float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
inline float ramp(float a, float b, float x) { // 0 at a, 1 at b, smooth
    const float t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
// How strong the game's crescent is on the side whose sine is s (1: the bright side).
inline float crescent(float s) { return clamp01(0.4f + 0.6f * s); }

// The crescent's profile along a radius, unclipped, 0..1 and above: at(0) is the line, below 0 inside.
struct Profile {
    static constexpr int INNER = 112, OUTER = 15;
    float v[INNER + OUTER + 1] = {};
    bool ok = false;
    float at(float t) const {
        const float i = t + INNER;
        if (!(i >= 0) || i >= INNER + OUTER) return i < 0 ? v[0] : 0;
        const int k = (int)i;
        return v[k] + (v[k + 1] - v[k]) * (i - k);
    }
};

// From the alpha of the game's 256 x 256 texture: both sides, where nothing is clipped.
inline Profile profile(const std::vector<uint8_t> &a, uint32_t w, uint32_t h) {
    Profile p;
    if (w != 256 || h != 256 || a.size() != 65536) return p;
    constexpr float DEG = 3.14159265f / 180;
    auto sample = [&](float r, float deg) {
        const float x = std::min(254.0f, std::max(0.0f, 127.5f + r * cosf(deg * DEG)));
        const float y = std::min(254.0f, std::max(0.0f, 127.5f + r * sinf(deg * DEG)));
        const int i = (int)x, j = (int)y;
        const float u = x - i, v = y - j;
        const uint8_t *q = &a[(size_t)j * 256 + i];
        return (q[0] * (1 - u) + q[1] * u) * (1 - v) + (q[256] * (1 - u) + q[257] * u) * v;
    };
    float n = 0;
    for (int side = 0; side < 2; side++)
        for (int d = 0; d <= 24; d += 2, n++) {
            const float deg = side ? 180.0f - d : (float)d, k = 1 / (255 * crescent(sinf(d * DEG)));
            float peak = LINE, best = -1;
            for (float r = 106; r <= 120; r += 0.25f)
                if (sample(r, deg) > best) best = sample(r, deg), peak = r;
            for (int i = 0; i <= Profile::INNER + Profile::OUTER; i++)
                p.v[i] += k * sample(std::max(0.0f, peak + i - Profile::INNER), deg);
        }
    for (float &v : p.v) v /= n;
    p.ok = p.at(0) > 0.5f; // a texture pack's circle of another kind: keep the game's
    return p;
}

// Distance to the tip's triangle (0, APEX), (+-HALF, BASE), negative inside.
inline float triangle(float x, float y) {
    x = fabsf(x);
    const float ex = TIP_HALF, ey = TIP_BASE - TIP_APEX, l = ex * ex + ey * ey; // its side, from the apex
    const float t = clamp01((x * ex + (y - TIP_APEX) * ey) / l), dx = x - t * ex, dy = y - TIP_APEX - t * ey;
    const bool outside = x * -ey + (y - TIP_APEX) * ex > 0; // of the side
    const float ds = sqrtf(dx * dx + dy * dy), db = TIP_BASE - y;
    if (!outside && db < 0) return -std::min(ds, -db);
    return outside ? ds : std::min(ds, x <= TIP_HALF ? db : 1e9f);
}

// The strength at a point, 0..1: the crescent, its line going round the tip, the tip filled.
inline float strength(const Profile &p, float x, float y) {
    const float r = sqrtf(x * x + y * y);
    if (r > TIP_APEX + Profile::OUTER) return 0;
    const float d = std::min(r - LINE, triangle(x, y));
    if (d >= Profile::OUTER) return 0;
    const float fill = 0.75f * ramp(LINE - 8, LINE + 4, r) * ramp(1, -3, d);
    return clamp01(std::max(p.at(d), fill) * crescent(r > 0 ? y / r : 0));
}

// A white BLP2, palettized, the shape in its alpha, every mipmap down to 1 texel (a level that is
// missing is not skipped by the client: a circle far away would be a full square); the outermost
// texels empty, as the decal's edge is stretched over the ground around it.
inline std::vector<uint8_t> texture(const Profile &p) {
    uint32_t n = TEXELS;
    const float step = 2 * HALF * EXTENT / n;
    std::vector<uint8_t> l((size_t)n * n), out(1172, 0);
    out.reserve(1172 + 2 * l.size() * 4 / 3 + 2);
    for (uint32_t y = 1; y + 1 < n; y++)
        for (uint32_t x = n / 2; x + 1 < n; x++) // the left half is the right one, mirrored
            l[(size_t)y * n + x] = l[(size_t)y * n + n - 1 - x] =
                (uint8_t)(255 * strength(p, (x + 0.5f - n / 2.0f) * step, (y + 0.5f - n / 2.0f) * step) + 0.5f);
    auto put = [&](size_t at, uint32_t v) { memcpy(&out[at], &v, 4); };
    memcpy(&out[0], "BLP2", 4);
    put(4, 1);
    out[8] = 1, out[9] = 8, out[10] = 8, out[11] = 1;
    put(12, n), put(16, n);
    for (uint32_t i = 0; i < 256; i++) put(148 + 4 * i, 0xFFFFFFFFu);
    for (int level = 0; n; level++, n /= 2) {
        const size_t o = out.size(), t = l.size();
        out.resize(o + t, 0); // indices: all white
        out.insert(out.end(), l.begin(), l.end());
        put(20 + 4 * level, (uint32_t)o), put(84 + 4 * level, (uint32_t)(2 * t));
        std::vector<uint8_t> m(t / 4);
        const uint32_t half = n / 2;
        for (uint32_t y = 1; y + 1 < half; y++)
            for (uint32_t x = 1; x + 1 < half; x++) {
                const uint8_t *q = &l[(size_t)y * 2 * n + x * 2];
                m[(size_t)y * half + x] = (uint8_t)((q[0] + q[1] + q[n] + q[n + 1] + 2) / 4);
            }
        l.swap(m);
    }
    return out;
}

} // namespace circletip
