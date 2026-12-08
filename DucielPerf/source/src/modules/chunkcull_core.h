// Map chunk cull for a long far clip (setting chunkcull, 0.9.65, default off).
// Pure rules, no client access: tests/test_chunkcull.cpp. Why and the client
// code they rest on: docs/far-clip.md, "chunkcull".
//
// What wmPass3 (0x6984F0) does to each map chunk of the far-clip square every
// frame, through 0x6C1F70 (per ADT area) -> 0x6AFAD0 (per chunk), splits in two:
//
//   render work    distance +0x78 / LOD +0xB8, and when the chunk's box meets
//                  the frustum's bounding box: its depth bucket, its WMOs'
//                  buckets, its liquid layers' buckets. The buckets are
//                  emptied after drawing every frame (0x680390), and the draw
//                  culls each chunk again against the frustum (0x6856C0:
//                  0x682F40 / 0x686180). So a chunk that is not in the view
//                  needs none of it.
//   lifetime work  the "unseen" timers +0xAC and the liquid layers' +0x30 grow
//                  by the frame time [0xC62510]; past 1 s / 5 s the chunk's
//                  detail doodads, buffers and liquid data are released.
//
// chunkcull:
//   - Footprint: the frustum's 8 corners (0xC7BCD8, the same ones the
//     frustum's bounding box 0xC7CB5C is made from) projected on the ground
//     plane, their convex hull grown by MARGIN. Anything inside the frustum
//     lies above or below this polygon, whatever its height, so a chunk whose
//     X/Y cell misses it cannot be drawn. Such a chunk gets no render work.
//   - Lifetime sweep: a chunk outside the footprint is updated once every K
//     frames, with the frustum box emptied for that call (no bucket) and the
//     frame time set to the exact time since it was last updated (Ages), so
//     its timers reach 1 s / 5 s at the same moment as before, give or take
//     K frames. A chunk inside the footprint is updated every frame, with
//     the same exact time (one frame, or more when it just came into view).
//   - Areas: an ADT area (16 x 16 chunks) whose whole square misses the
//     footprint is not walked at all, except on its turn (one frame in K),
//     when all its chunks get their lifetime update. Its square comes from
//     its grid index through GridMap, learned from the chunks' own boxes and
//     checked on every chunk seen; any mismatch stops area skipping for good.
//   - WMO stamp: 0x6816F0 moves a WMO into its depth bucket once per chunk
//     that references it (hundreds of times for a city WMO). The bucket only
//     depends on the WMO and the camera, so the first move of a frame is
//     kept and the others dropped.
#pragma once

#include <stdint.h>
#include <string.h>

namespace chunkcull {

constexpr float CHUNK = 533.33333f / 16; // map chunk size, yards
constexpr float MARGIN = 8.0f;           // yards around the footprint
constexpr uint32_t K = 8;                // lifetime sweep: one frame in K
constexpr float BIG = 1e30f;

inline bool finite(float v) { return v == v && v < BIG && v > -BIG; }

// Depth buckets: 0x6818B0 / 0x6816F0 / 0x681970 take depth * 0.03 (0x810174)
// - 0.5 (0x86861C), rounded by fistp (round to nearest, control word 0x027F),
// negative -> 0, 32 or more -> not linked (never drawn through the buckets).
constexpr float BUCKET_SCALE = 0.03f;
constexpr float DEPTH_LIMIT = 32 / BUCKET_SCALE; // 1066.7 yards
inline int clientBucket(float depth) {
    float v = depth * BUCKET_SCALE - 0.5f;
    if (!(v > -1e9f && v < 1e9f)) return v > 0 ? 1 << 30 : -(1 << 30);
    float f = (float)(int)v; // toward zero
    if (v < 0 && f != v) f -= 1; // floor
    float frac = v - f;
    int b = (int)f;
    if (frac > 0.5f || (frac == 0.5f && (b & 1))) b++; // nearest, ties to even
    return b;
}

// ---------------------------------------------------------------------------
// Footprint: convex polygon on the ground plane
// ---------------------------------------------------------------------------

struct Footprint {
    int n = 0;          // edges
    float nx[9], ny[9]; // outward unit normals (8 hull edges, + 1 depth cut)
    float lim[9];       // inside: nx*x + ny*y <= lim (margin included)
    float x0, y0, x1, y1; // bounding box, margin included
    float margin = 0;
    bool valid = false;

    // corners: 8 x (x, y, z). False (valid = false) when they are not usable:
    // the caller then culls nothing.
    bool build(const float *corners, float margin_) {
        const float margin = margin_;
        this->margin = margin_;
        valid = false;
        n = 0;
        float px[8], py[8];
        for (int i = 0; i < 8; i++) {
            px[i] = corners[3 * i];
            py[i] = corners[3 * i + 1];
            if (!finite(px[i]) || !finite(py[i]) || !finite(corners[3 * i + 2])) return false;
        }
        // Sort by x, then y (8 points: insertion sort).
        int idx[8];
        for (int i = 0; i < 8; i++) idx[i] = i;
        for (int i = 1; i < 8; i++)
            for (int j = i; j > 0; j--) {
                int a = idx[j - 1], b = idx[j];
                if (px[a] < px[b] || (px[a] == px[b] && py[a] <= py[b])) break;
                idx[j - 1] = b;
                idx[j] = a;
            }
        // Andrew's monotone chain, counter-clockwise.
        int h[17], k = 0;
        auto cross = [&](int o, int a, int b) {
            return (px[a] - px[o]) * (py[b] - py[o]) - (py[a] - py[o]) * (px[b] - px[o]);
        };
        for (int i = 0; i < 8; i++) {
            while (k >= 2 && cross(h[k - 2], h[k - 1], idx[i]) <= 0) k--;
            h[k++] = idx[i];
        }
        for (int i = 6, t = k + 1; i >= 0; i--) {
            while (k >= t && cross(h[k - 2], h[k - 1], idx[i]) <= 0) k--;
            h[k++] = idx[i];
        }
        int m = k - 1; // last point repeats the first
        if (m < 3) return false;
        x0 = y0 = BIG;
        x1 = y1 = -BIG;
        for (int i = 0; i < m; i++) {
            int a = h[i], b = h[i + 1];
            float ex = px[b] - px[a], ey = py[b] - py[a];
            float len2 = ex * ex + ey * ey;
            if (len2 < 1e-6f) continue;
            float inv = 1.0f / sqrtf_(len2);
            // Counter-clockwise: outward normal is (ey, -ex).
            nx[n] = ey * inv;
            ny[n] = -ex * inv;
            lim[n] = nx[n] * px[a] + ny[n] * py[a] + margin;
            n++;
            if (px[a] < x0) x0 = px[a];
            if (py[a] < y0) y0 = py[a];
            if (px[a] > x1) x1 = px[a];
            if (py[a] > y1) y1 = py[a];
        }
        if (n < 3) return false;
        x0 -= margin;
        y0 -= margin;
        x1 += margin;
        y1 += margin;
        valid = true;
        return true;
    }

    // Does the rectangle [ax0, ax1] x [ay0, ay1] meet the polygon? Exact
    // separating-axis test (the rectangle's two axes, then the polygon's edges).
    // extra: the polygon grown by that much more (an object reach).
    bool touches(float ax0, float ay0, float ax1, float ay1, float extra = 0) const {
        if (!valid) return true;
        if (ax0 > x1 + extra || ax1 < x0 - extra || ay0 > y1 + extra || ay1 < y0 - extra) return false;
        for (int i = 0; i < n; i++) {
            float mx = nx[i] >= 0 ? ax0 : ax1, my = ny[i] >= 0 ? ay0 : ay1; // the rectangle's lowest corner
            if (nx[i] * mx + ny[i] * my > lim[i] + extra) return false;
        }
        return true;
    }

    // Does the disc (cx, cy, r) meet the polygon? extra: added to the margin
    // (-margin: the bare polygon). Edge axes only: may keep a disc just past a
    // vertex (never drops one that meets it).
    bool touchesDisc(float cx, float cy, float r, float extra = 0) const {
        if (!valid) return true;
        float g = r + extra;
        if (cx - g > x1 || cx + g < x0 || cy - g > y1 || cy + g < y0) return false;
        for (int i = 0; i < n; i++)
            if (nx[i] * cx + ny[i] * cy - g > lim[i]) return false;
        return true;
    }

    // Keep only the side where (ax, ay) . p <= limit (+ the margin): the depth
    // cut. (ax, ay) must be a unit vector. Adding an axis to the test keeps it
    // conservative (it only ever separates from a region that holds the cut
    // polygon). Once per build.
    void cut(float ax, float ay, float limit) {
        if (!valid || n >= 9) return;
        nx[n] = ax;
        ny[n] = ay;
        lim[n] = limit + margin;
        n++;
    }

    // Babylonian square root: no <math.h> needed by the DLL's core headers.
    static float sqrtf_(float v) {
        if (v <= 0) return 0;
        float r = v > 1 ? v : 1;
        for (int i = 0; i < 40; i++) {
            float nr = 0.5f * (r + v / r);
            if (nr == r) break;
            r = nr;
        }
        return r;
    }
};

// ---------------------------------------------------------------------------
// GridMap: chunk grid index -> ground position, learned from the chunks
// ---------------------------------------------------------------------------
//
// Each world axis u (0 = x, 1 = y) is assumed to follow one of the two grid
// indices k (0 = chunk +0x8C, 1 = chunk +0x90) with a step of +CHUNK or
// -CHUNK: centre_u = off + s * CHUNK * g_k. Every sample (a chunk's index and
// box) eliminates the combinations it contradicts. Ready when, after enough
// samples spread over several indices, exactly one combination is left for
// each axis and they use different indices. Once ready, any sample that
// contradicts it (or a box that is not one chunk wide) breaks it for good.

struct GridMap {
    static constexpr float TOL = 0.5f;
    static constexpr uint32_t NEED = 64;
    uint8_t alive = 0xFF;   // bit u*4 + k*2 + (s < 0)
    float off[8];
    bool have[8] = {};
    uint32_t samples = 0;
    uint32_t gmin[2] = {0xFFFFFFFFu, 0xFFFFFFFFu}, gmax[2] = {0, 0};
    bool ready = false, broken = false;
    int ku[2] = {-1, -1}; // chosen index per world axis
    float su[2] = {0, 0}, offu[2] = {0, 0};

    static int bit(int u, int k, int neg) { return u * 4 + k * 2 + neg; }

    // g: (+0x8C, +0x90); lo / hi: the chunk's box min / max (x, y).
    void sample(const uint32_t g[2], const float lo[2], const float hi[2]) {
        if (broken) return;
        for (int u = 0; u < 2; u++) {
            float w = hi[u] - lo[u];
            if (!(w > CHUNK - TOL && w < CHUNK + TOL)) { // not a one-chunk cell
                broken = true;
                ready = false;
                return;
            }
        }
        if (ready) {
            for (int u = 0; u < 2; u++) {
                float c = 0.5f * (lo[u] + hi[u]);
                float d = c - (offu[u] + su[u] * CHUNK * (float)g[ku[u]]);
                if (d > TOL || d < -TOL) {
                    broken = true;
                    ready = false;
                    return;
                }
            }
            return;
        }
        for (int k = 0; k < 2; k++) {
            if (g[k] < gmin[k]) gmin[k] = g[k];
            if (g[k] > gmax[k]) gmax[k] = g[k];
        }
        for (int u = 0; u < 2; u++) {
            float c = 0.5f * (lo[u] + hi[u]);
            for (int k = 0; k < 2; k++)
                for (int neg = 0; neg < 2; neg++) {
                    int b = bit(u, k, neg);
                    if (!(alive & (1 << b))) continue;
                    float s = neg ? -1.0f : 1.0f;
                    float o = c - s * CHUNK * (float)g[k];
                    if (!have[b]) {
                        have[b] = true;
                        off[b] = o;
                    } else if (o - off[b] > TOL || off[b] - o > TOL) {
                        alive &= (uint8_t) ~(1 << b);
                    }
                }
        }
        samples++;
        if (samples < NEED || gmax[0] - gmin[0] < 2 || gmax[1] - gmin[1] < 2) return;
        int pick[2] = {-1, -1};
        for (int u = 0; u < 2; u++) {
            int found = 0;
            for (int b = u * 4; b < u * 4 + 4; b++)
                if (alive & (1 << b)) {
                    found++;
                    pick[u] = b;
                }
            if (found != 1) {
                if (found == 0) broken = true; // no combination fits: give up
                return;
            }
        }
        int k0 = (pick[0] >> 1) & 1, k1 = (pick[1] >> 1) & 1;
        if (k0 == k1) {
            broken = true;
            return;
        }
        for (int u = 0; u < 2; u++) {
            ku[u] = (pick[u] >> 1) & 1;
            su[u] = (pick[u] & 1) ? -1.0f : 1.0f;
            offu[u] = off[pick[u]];
        }
        ready = true;
    }

    // The ground square of the ADT area with grid index a (area +0x88 = chunk
    // +0x8C >> 4, area +0x8C = chunk +0x90 >> 4), grown by TOL. False when not
    // ready.
    bool areaRect(const uint32_t a[2], float *x0, float *y0, float *x1, float *y1) const {
        if (!ready || broken) return false;
        float lo[2], hi[2];
        for (int u = 0; u < 2; u++) {
            float g0 = (float)(a[ku[u]] * 16), g1 = g0 + 15;
            float c0 = offu[u] + su[u] * CHUNK * g0, c1 = offu[u] + su[u] * CHUNK * g1;
            lo[u] = (c0 < c1 ? c0 : c1) - 0.5f * CHUNK - TOL;
            hi[u] = (c0 < c1 ? c1 : c0) + 0.5f * CHUNK + TOL;
        }
        *x0 = lo[0];
        *y0 = lo[1];
        *x1 = hi[0];
        *y1 = hi[1];
        return true;
    }
};

// ---------------------------------------------------------------------------
// Ages: when each chunk was last updated, and the time since
// ---------------------------------------------------------------------------
//
// One slot per grid cell modulo 256 (the far-clip square is narrower than 256
// chunks: the caller checks), holding the chunk's address and the pass it was
// last updated in. Cumulative time per pass in a ring of 256. A chunk alive
// in the square is updated at least every 2K - 1 passes: every K at most while its area
// is walked, and its area's turn comes within K once the area is skipped.
// A larger gap or another address means a new chunk (or one reloaded in that
// cell): it ages by the current frame only.

struct Ages {
    struct Slot {
        uint32_t chunk, pass;
    };
    static constexpr uint32_t SLOTS = 1u << 16;
    Slot *slots = nullptr; // SLOTS entries, zeroed by the caller
    double cum[256] = {};
    uint32_t pass = 0;
    uint64_t fresh = 0; // statistics: chunks aged as new

    void beginPass(float frameTime) {
        double prev = cum[pass & 255];
        pass++;
        cum[pass & 255] = prev + (double)frameTime;
    }
    Slot &slot(uint32_t gx, uint32_t gy) { return slots[((gy & 255) << 8) | (gx & 255)]; }
    bool known(const Slot &s, uint32_t chunk) const { return s.chunk == chunk && pass - s.pass < 2 * K; }
    // Due for its lifetime update this pass.
    bool due(const Slot &s, uint32_t chunk) const { return !known(s, chunk) || pass - s.pass >= K; }
    // Time to age the chunk by in this pass's update, then mark it updated.
    float take(Slot &s, uint32_t chunk) {
        double t;
        if (known(s, chunk)) {
            t = cum[pass & 255] - cum[s.pass & 255];
        } else {
            t = cum[pass & 255] - cum[(pass - 1) & 255];
            fresh++;
        }
        s.chunk = chunk;
        s.pass = pass;
        return (float)t;
    }
};

// How far an object (centre c, radius r) reaches beyond the chunk box
// lo..hi (x, y, z): r plus the centre's distance to the box (as dx + dy + dz,
// never less than the true distance). If the box grown by that much on every
// side misses the footprint (or the frustum), the object's sphere cannot meet
// it either.
inline float objectReach(const float c[3], float r, const float lo[3], const float hi[3]) {
    float s = r < 0 ? -r : r;
    for (int k = 0; k < 3; k++) s += c[k] < lo[k] ? lo[k] - c[k] : (c[k] > hi[k] ? c[k] - hi[k] : 0);
    return s;
}

// ---------------------------------------------------------------------------
// Frustum3: the frustum's planes from its 8 corners
// ---------------------------------------------------------------------------
//
// Corners as the client writes them at 0xC7BCD8 (0x5C43B0): 0-3 near, 4-7
// far, each four in order around the rectangle (read in game: the far four
// go round, and the near four sit at the camera). Planes: the far plane and
// the four sides (through near i, far i, far i+1); the near plane only when
// the near corners are spread (they are a point here, so it is left out:
// fewer planes only keeps more). Each normal is unit length and points out;
// every plane is oriented with the corners' centroid inside. build() checks
// that all 8 corners lie inside every plane (1 yard): another corner order
// fails it, and then nothing is culled in 3D.

struct Frustum3 {
    int n = 0;
    float nx[6], ny[6], nz[6], d[6]; // outside: n . p + d > 0
    bool valid = false;

    bool plane(const float *a, const float *b, const float *c, const float *centre) {
        float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        float vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        float x = uy * vz - uz * vy, y = uz * vx - ux * vz, z = ux * vy - uy * vx;
        float len2 = x * x + y * y + z * z;
        if (!(len2 > 1e-6f)) return false;
        float inv = 1.0f / Footprint::sqrtf_(len2);
        x *= inv;
        y *= inv;
        z *= inv;
        float dd = -(x * a[0] + y * a[1] + z * a[2]);
        if (x * centre[0] + y * centre[1] + z * centre[2] + dd > 0) {
            x = -x;
            y = -y;
            z = -z;
            dd = -dd;
        }
        nx[n] = x;
        ny[n] = y;
        nz[n] = z;
        d[n] = dd;
        n++;
        return true;
    }

    bool build(const float *corners) {
        valid = false;
        n = 0;
        for (int i = 0; i < 24; i++)
            if (!finite(corners[i])) return false;
        float centre[3] = {0, 0, 0};
        for (int i = 0; i < 8; i++)
            for (int k = 0; k < 3; k++) centre[k] += corners[3 * i + k] / 8;
        const float *nr = corners, *fr = corners + 12;
        if (!plane(fr, fr + 3, fr + 6, centre)) return false; // far
        for (int i = 0; i < 4; i++) {
            int j = (i + 1) & 3;
            // Side i: near i, far i, far j (near i is the camera when the near
            // corners coincide).
            if (!plane(nr + 3 * i, fr + 3 * i, fr + 3 * j, centre)) return false;
        }
        float spread = 0;
        for (int i = 1; i < 4; i++)
            for (int k = 0; k < 3; k++) {
                float v = nr[3 * i + k] - nr[k];
                spread += v < 0 ? -v : v;
            }
        if (spread > 1.0f) plane(nr, nr + 3, nr + 6, centre); // near (optional)
        for (int p = 0; p < n; p++)
            for (int i = 0; i < 8; i++) {
                const float *q = corners + 3 * i;
                if (nx[p] * q[0] + ny[p] * q[1] + nz[p] * q[2] + d[p] > 1.0f) return false;
            }
        valid = true;
        return true;
    }

    // The box lo..hi lies wholly outside one plane, by more than margin.
    bool boxOutside(const float lo[3], const float hi[3], float margin) const {
        if (!valid) return false;
        for (int p = 0; p < n; p++) {
            // The box corner deepest inside: the lowest n . q.
            float x = nx[p] >= 0 ? lo[0] : hi[0], y = ny[p] >= 0 ? lo[1] : hi[1], z = nz[p] >= 0 ? lo[2] : hi[2];
            if (nx[p] * x + ny[p] * y + nz[p] * z + d[p] > margin) return true;
        }
        return false;
    }

    bool sphereOutside(const float c[3], float r, float margin) const {
        if (!valid) return false;
        if (r < 0) r = -r;
        for (int p = 0; p < n; p++)
            if (nx[p] * c[0] + ny[p] * c[1] + nz[p] * c[2] + d[p] > r + margin) return true;
        return false;
    }
};

constexpr float MARGIN3 = 4.0f; // yards outside the planes before a box or sphere is culled

// Per chunk: the largest reach of its objects, measured when its object list
// was last walked; trusted for fewer than K passes.
struct ReachCache {
    struct Slot {
        uint32_t chunk, pass;
        float reach;
    };
    static constexpr uint32_t SLOTS = 1u << 16;
    Slot *slots = nullptr; // SLOTS entries, zeroed by the caller
    Slot &slot(uint32_t gx, uint32_t gy) { return slots[((gy & 255) << 8) | (gx & 255)]; }
    static bool fresh(const Slot &s, uint32_t chunk, uint32_t pass) { return s.chunk == chunk && pass - s.pass < K; }
};

// An area's lifetime turn: one pass in K, neighbours on different passes.
inline bool areaDue(uint32_t ax, uint32_t ay, uint32_t pass) { return ((ax + 3 * ay) % K) == pass % K; }

// ---------------------------------------------------------------------------
// Stamp: has this map object (a chunk's +0xE4 reference) been put in its
// depth bucket in this pass? Static storage: 512 KB per table.
// ---------------------------------------------------------------------------

struct Stamp {
    static constexpr uint32_t BITS = 16;
    static constexpr uint32_t SIZE = 1u << BITS; // the map objects of a city frame are several thousand
    static constexpr uint32_t FULL = SIZE / 2;
    uint32_t keys[SIZE];
    uint32_t gens[SIZE] = {};
    uint32_t gen = 0, used = 0;

    void begin() {
        used = 0;
        if (++gen == 0) {
            memset(gens, 0, sizeof gens);
            gen = 1;
        }
    }
    // True: already stamped this pass. False: stamped now, or the table is
    // half full and it was not (the caller then always moves: as the client).
    bool seen(uint32_t wmo) {
        uint32_t h = (wmo * 2654435761u) >> (32 - BITS);
        for (uint32_t i = h;; i = (i + 1) & (SIZE - 1)) {
            if (gens[i] != gen) {
                if (used >= FULL) return false;
                gens[i] = gen;
                keys[i] = wmo;
                used++;
                return false;
            }
            if (keys[i] == wmo) return true;
        }
    }
    bool has(uint32_t wmo) const {
        uint32_t h = (wmo * 2654435761u) >> (32 - BITS);
        for (uint32_t i = h;; i = (i + 1) & (SIZE - 1)) {
            if (gens[i] != gen) return false;
            if (keys[i] == wmo) return true;
        }
    }
};

} // namespace chunkcull
