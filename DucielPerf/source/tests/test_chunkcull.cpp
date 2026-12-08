// Test for the map chunk cull (src/modules/chunkcull_core.h, setting chunkcull).
//
// Footprint: random frusta (camera anywhere, any yaw / pitch, far clip up to
// 2200); a chunk cell that a point of the real frustum projects into must
// always be kept (no chunk missing), and the cull must drop most of the
// far-clip square when looking level. GridMap: learns the client's layout
// (both index orders and signs) from chunk boxes and breaks on a wrong box.
// Ages: a simulated chunk set with areas skipped on their turn, chunks moving
// in and out of the footprint: every chunk's summed aging equals the real
// elapsed time and nothing goes 2K frames
// without an update. Stamp: first move kept, cap respected.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <vector>

#include "../src/modules/chunkcull_core.h"

using namespace chunkcull;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-70s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint32_t g_seed = 1234;
static float frand() {
    g_seed = g_seed * 1103515245u + 12345u;
    return (float)((g_seed >> 8) & 0xFFFFFF) / (float)0x1000000;
}

struct V3 {
    float x, y, z;
};
static V3 add(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static V3 mul(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }

// A perspective frustum: 8 corners, and a point sampler inside it.
struct Frustum {
    V3 eye, f, r, u;
    float n, fa, tx, ty; // near, far, tan(half fov x / y)
    void corners(float *out) const {
        int k = 0;
        for (int d = 0; d < 2; d++) {
            float dist = d ? fa : n;
            for (int sy = -1; sy <= 1; sy += 2)
                for (int sx = -1; sx <= 1; sx += 2) {
                    V3 p = add(add(add(eye, mul(f, dist)), mul(r, sx * tx * dist)), mul(u, sy * ty * dist));
                    out[k++] = p.x;
                    out[k++] = p.y;
                    out[k++] = p.z;
                }
        }
    }
    V3 sample() const {
        float dist = n + (fa - n) * frand();
        float a = (2 * frand() - 1) * tx * dist, b = (2 * frand() - 1) * ty * dist;
        return add(add(add(eye, mul(f, dist)), mul(r, a)), mul(u, b));
    }
};

static Frustum makeFrustum(float yaw, float pitch, float far) {
    Frustum F;
    F.eye = {-8846 + 200 * frand(), 647 + 200 * frand(), 90 + 300 * frand()};
    F.f = {cosf(pitch) * cosf(yaw), cosf(pitch) * sinf(yaw), sinf(pitch)};
    F.r = {sinf(yaw), -cosf(yaw), 0};
    // u = r x f
    F.u = {F.r.y * F.f.z - F.r.z * F.f.y, F.r.z * F.f.x - F.r.x * F.f.z, F.r.x * F.f.y - F.r.y * F.f.x};
    F.n = 0.2f;
    F.fa = far;
    F.ty = tanf(0.5f * 1.5708f * 0.75f);
    F.tx = F.ty * (16.0f / 9.0f);
    return F;
}

static void testFootprint() {
    printf("footprint\n");
    bool noneMissing = true, allValid = true, discOk = true;
    double keptLevel = 0;
    int levelRuns = 0;
    for (int run = 0; run < 400; run++) {
        float yaw = 6.2832f * frand();
        float pitch = run < 200 ? 0.15f * (2 * frand() - 1) : 1.5f * (2 * frand() - 1);
        Frustum F = makeFrustum(yaw, pitch, 2200);
        float c[24];
        F.corners(c);
        Footprint fp;
        if (!fp.build(c, MARGIN)) {
            allValid = false;
            continue;
        }
        // Points of the frustum: the cell they fall in must be kept (margin 0 check).
        for (int i = 0; i < 3000; i++) {
            V3 p = F.sample();
            float cx0 = floorf(p.x / CHUNK) * CHUNK, cy0 = floorf(p.y / CHUNK) * CHUNK;
            if (!fp.touches(cx0, cy0, cx0 + CHUNK, cy0 + CHUNK)) noneMissing = false;
        }
        // Objects reaching into the frustum (a sphere of radius r up to 56 around
        // a centre q, holding a frustum point): their chunk (the cell of q) is in
        // view or in the band (64 yd), and the disc test keeps them, with and
        // without the margin.
        Footprint band;
        band.build(c, MARGIN + 64);
        for (int i = 0; i < 3000; i++) {
            V3 p = F.sample();
            float r = 1 + 55 * frand(), a = 6.2832f * frand(), d = r * frand();
            float qx = p.x + d * cosf(a), qy = p.y + d * sinf(a);
            float cx0 = floorf(qx / CHUNK) * CHUNK, cy0 = floorf(qy / CHUNK) * CHUNK;
            bool chunkSeen = fp.touches(cx0, cy0, cx0 + CHUNK, cy0 + CHUNK) ||
                             band.touches(cx0, cy0, cx0 + CHUNK, cy0 + CHUNK);
            if (!chunkSeen || !fp.touchesDisc(qx, qy, r) || !fp.touchesDisc(qx, qy, r, -fp.margin))
                discOk = false;
            // Reach cache: for a cell that references the object (its own or a
            // neighbour up to 2 chunks away), the cell grown by the reach meets
            // the footprint, so a cached reach never hides it.
            float rx0 = cx0 + CHUNK * (int)(5 * frand() - 2), ry0 = cy0 + CHUNK * (int)(5 * frand() - 2);
            const float oc[3] = {qx, qy, p.z}, blo[3] = {rx0, ry0, p.z - 300 * frand()},
                        bhi[3] = {rx0 + CHUNK, ry0 + CHUNK, blo[2] + 20};
            float reach = objectReach(oc, r, blo, bhi);
            if (!fp.touches(rx0, ry0, rx0 + CHUNK, ry0 + CHUNK, reach)) discOk = false;
        }
        if (run < 200) {
            // Share of the 139 x 139 square kept.
            int kept = 0, total = 0;
            float bx = floorf(F.eye.x / CHUNK) * CHUNK, by = floorf(F.eye.y / CHUNK) * CHUNK;
            for (int gy = -69; gy <= 69; gy++)
                for (int gx = -69; gx <= 69; gx++) {
                    float x0 = bx + gx * CHUNK, y0 = by + gy * CHUNK;
                    total++;
                    if (fp.touches(x0, y0, x0 + CHUNK, y0 + CHUNK)) kept++;
                }
            keptLevel += (double)kept / total;
            levelRuns++;
        }
    }
    check("footprint built for every frustum", allValid);
    check("every frustum point's chunk is kept (3000 points x 400 frusta)", noneMissing);
    check("objects reaching the frustum: chunk in view or band, disc kept", discOk);
    double share = keptLevel / levelRuns;
    printf("    level camera, far clip 2200: %.1f%% of the 139 x 139 square kept\n", 100 * share);
    check("level camera keeps under 30% of the square", share < 0.30);

    // Depth cut: a chunk the cut drops (its whole cell beyond DEPTH_LIMIT + the
    // margin along the camera direction) has every point at client bucket 32+.
    bool cutOk = true, cutHelps = false;
    for (int run = 0; run < 200; run++) {
        float yaw = 6.2832f * frand();
        Frustum F = makeFrustum(yaw, 0.3f * (2 * frand() - 1), 2200);
        float c[24];
        F.corners(c);
        Footprint fp, full;
        fp.build(c, MARGIN);
        full = fp;
        float ax = cosf(yaw), ay = sinf(yaw), d = -(ax * F.eye.x + ay * F.eye.y);
        fp.cut(ax, ay, DEPTH_LIMIT - d);
        int keptFull = 0, keptCut = 0;
        float bx = floorf(F.eye.x / CHUNK) * CHUNK, by = floorf(F.eye.y / CHUNK) * CHUNK;
        for (int gy = -69; gy <= 69; gy++)
            for (int gx = -69; gx <= 69; gx++) {
                float x0 = bx + gx * CHUNK, y0 = by + gy * CHUNK;
                bool f = full.touches(x0, y0, x0 + CHUNK, y0 + CHUNK), k = fp.touches(x0, y0, x0 + CHUNK, y0 + CHUNK);
                keptFull += f;
                keptCut += k;
                if (f && !k)
                    for (int s = 0; s < 16; s++) {
                        float px = x0 + CHUNK * frand(), py = y0 + CHUNK * frand();
                        if (clientBucket(ax * px + ay * py + d) < 32) cutOk = false;
                    }
            }
        if (keptCut * 2 < keptFull) cutHelps = true;
    }
    check("depth cut: every dropped chunk point is at bucket 32 or more", cutOk);
    check("depth cut: halves the chunks in view at far clip 2200 (some frusta)", cutHelps);
    check("client bucket: 0 / 31 / 32 / negative", clientBucket(10) == 0 && clientBucket(1066.0f) == 31 &&
                                                       clientBucket(1067.0f) == 32 && clientBucket(-50) < 0);

    Footprint bad;
    float nanc[24] = {};
    nanc[4] = NAN;
    check("NaN corner: not valid, nothing culled", !bad.build(nanc, MARGIN) && bad.touches(1e6f, 1e6f, 1e6f + 1, 1e6f + 1));
    float flat[24] = {};
    check("degenerate corners: not valid", !bad.build(flat, MARGIN));
}

// Chunk box for grid index (gx, gy) in the client's layout:
// world x follows +0x90 decreasing, world y follows +0x8C decreasing (the usual
// WoW layout), or a variant for the other cases.
static void boxOf(int layout, uint32_t gx, uint32_t gy, float lo[2], float hi[2]) {
    const float O = 32 * 16 * CHUNK;
    float a = (float)gx, b = (float)gy;
    float cx, cy;
    switch (layout) {
    case 0: cx = O - (b + 0.5f) * CHUNK; cy = O - (a + 0.5f) * CHUNK; break;
    case 1: cx = O - (a + 0.5f) * CHUNK; cy = O - (b + 0.5f) * CHUNK; break;
    case 2: cx = (a + 0.5f) * CHUNK - O; cy = O - (b + 0.5f) * CHUNK; break;
    default: cx = (b + 0.5f) * CHUNK - O; cy = (a + 0.5f) * CHUNK - O; break;
    }
    lo[0] = cx - CHUNK / 2;
    hi[0] = cx + CHUNK / 2;
    lo[1] = cy - CHUNK / 2;
    hi[1] = cy + CHUNK / 2;
}

static void testGridMap() {
    printf("grid map\n");
    for (int layout = 0; layout < 4; layout++) {
        GridMap gm;
        for (int i = 0; i < 300; i++) {
            uint32_t g[2] = {500 + (uint32_t)(frand() * 139), 560 + (uint32_t)(frand() * 139)};
            float lo[2], hi[2];
            boxOf(layout, g[0], g[1], lo, hi);
            gm.sample(g, lo, hi);
        }
        char what[96];
        snprintf(what, sizeof what, "layout %d learned", layout);
        check(what, gm.ready && !gm.broken);
        // Every chunk of an area lies inside the area's square.
        bool inside = true;
        for (int t = 0; t < 50; t++) {
            uint32_t a[2] = {31 + (uint32_t)(frand() * 9), 35 + (uint32_t)(frand() * 9)};
            float x0, y0, x1, y1;
            if (!gm.areaRect(a, &x0, &y0, &x1, &y1)) {
                inside = false;
                break;
            }
            for (uint32_t i = 0; i < 16; i++)
                for (uint32_t j = 0; j < 16; j++) {
                    float lo[2], hi[2];
                    boxOf(layout, a[0] * 16 + i, a[1] * 16 + j, lo, hi);
                    if (lo[0] < x0 || hi[0] > x1 || lo[1] < y0 || hi[1] > y1) inside = false;
                }
            if (x1 - x0 > 16 * CHUNK + 2 || y1 - y0 > 16 * CHUNK + 2) inside = false; // and not much more
        }
        snprintf(what, sizeof what, "layout %d: area squares hold their 256 chunks", layout);
        check(what, inside);
        // A chunk elsewhere than the learned layout says: broken, no area rect.
        uint32_t g[2] = {600, 600};
        float lo[2], hi[2];
        boxOf(layout, 600, 601, lo, hi);
        gm.sample(g, lo, hi);
        float d0, d1, d2, d3;
        snprintf(what, sizeof what, "layout %d: contradicting chunk breaks it", layout);
        check(what, gm.broken && !gm.areaRect(g, &d0, &d1, &d2, &d3));
    }
    GridMap few;
    for (int i = 0; i < 10; i++) {
        uint32_t g[2] = {500u + i, 600u + i};
        float lo[2], hi[2];
        boxOf(0, g[0], g[1], lo, hi);
        few.sample(g, lo, hi);
    }
    check("not ready after a few samples", !few.ready);
    GridMap wide;
    uint32_t g[2] = {500, 600};
    float lo[2] = {0, 0}, hi[2] = {40, 33.3333f};
    wide.sample(g, lo, hi);
    check("a box wider than one chunk breaks it", wide.broken);
}

// Simulation: 64 x 64 chunks (16 areas), an in-view window that moves, areas
// outside the window skipped except on their turn. Reference: each chunk's
// real unseen time since the start; aging: what the chunk got through take().
static void testAges() {
    printf("ages\n");
    const int W = 64;
    std::vector<Ages::Slot> slots(Ages::SLOTS);
    Ages ages;
    ages.slots = slots.data();
    std::vector<double> aged(W * W, 0.0), real(W * W, 0.0), start(W * W, 0.0);
    std::vector<uint32_t> lastPass(W * W, 0);
    bool gapOk = true, timeOk = true;
    double now = 0;
    for (int frame = 0; frame < 2000; frame++) {
        float dt = 0.008f + 0.03f * frand();
        if (frame % 97 == 0) dt = 0.25f; // a hitch
        ages.beginPass(dt);
        now += dt;
        int wx = (frame / 7) % W, wy = (frame / 11) % W; // view window corner
        auto inView = [&](int x, int y) {
            int dx = (x - wx + W) % W, dy = (y - wy + W) % W;
            return dx < 20 && dy < 12;
        };
        for (int ay = 0; ay < W / 16; ay++)
            for (int ax = 0; ax < W / 16; ax++) {
                bool areaInView = false;
                for (int y = ay * 16; y < ay * 16 + 16; y++)
                    for (int x = ax * 16; x < ax * 16 + 16; x++)
                        if (inView(x, y)) areaInView = true;
                bool sweep = !areaInView;
                if (sweep && !areaDue(ax, ay, ages.pass)) continue; // area skipped
                for (int y = ay * 16; y < ay * 16 + 16; y++)
                    for (int x = ax * 16; x < ax * 16 + 16; x++) {
                        int i = y * W + x;
                        uint32_t chunk = 0x10000000u + 0x900u * i;
                        Ages::Slot &s = ages.slot(x, y);
                        bool update = inView(x, y) || sweep || ages.due(s, chunk);
                        if (!update) continue;
                        if (lastPass[i] && ages.pass - lastPass[i] > 2 * K - 1) gapOk = false;
                        if (!lastPass[i]) start[i] = now - dt; // first sight: one frame
                        lastPass[i] = ages.pass;
                        aged[i] += ages.take(s, chunk);
                        real[i] = now - start[i];
                    }
            }
    }
    // Each chunk's aging adds up to the time from its first sight to its last update.
    for (int i = 0; i < W * W; i++)
        if (fabs(aged[i] - real[i]) > 1e-3) timeOk = false;
    check("no chunk goes more than 2K-1 frames without an update", gapOk);
    check("each chunk aged by exactly the elapsed time", timeOk);
    printf("    chunks aged as new: %llu (the first pass: %d)\n", (unsigned long long)ages.fresh, W * W);
    check("only first sightings are new", ages.fresh == (uint64_t)(W * W));

    // A chunk reloaded at another address in the same cell: new, one frame.
    Ages::Slot &s = ages.slot(3, 3);
    ages.beginPass(0.016f);
    float t = ages.take(s, 0xDEAD0000u);
    check("another chunk in the same cell ages by one frame", fabsf(t - 0.016f) < 1e-5f);
}

static void testStamp() {
    printf("stamp\n");
    static Stamp st;
    st.begin();
    bool ok = !st.seen(0x1000) && st.seen(0x1000) && !st.seen(0x2000) && st.has(0x1000) && !st.has(0x3000);
    check("first move kept, repeats dropped", ok);
    st.begin();
    check("new pass: forgotten", !st.has(0x1000) && !st.seen(0x1000));
    st.begin();
    uint32_t dropped = 0;
    for (uint32_t i = 0; i < 3 * Stamp::FULL; i++) {
        uint32_t w = 0x100000 + 0x400 * i;
        st.seen(w);
        if (st.seen(w)) dropped++;
    }
    check("past half full: later WMOs always moved", dropped == Stamp::FULL);
}

// The client's corner order: 0-3 near, 4-7 far, each four going round.
static void cyclicCorners(const Frustum &F, float *out) {
    static const int sx[4] = {-1, 1, 1, -1}, sy[4] = {-1, -1, 1, 1};
    int k = 0;
    for (int d = 0; d < 2; d++) {
        float dist = d ? F.fa : F.n;
        for (int i = 0; i < 4; i++) {
            V3 p = add(add(add(F.eye, mul(F.f, dist)), mul(F.r, sx[i] * F.tx * dist)), mul(F.u, sy[i] * F.ty * dist));
            out[k++] = p.x;
            out[k++] = p.y;
            out[k++] = p.z;
        }
    }
}

static void testFrustum3() {
    printf("frustum 3D\n");
    // Points are sampled on the faces too: float rounding there is ~0.001 yd at
    // these coordinates (the game uses MARGIN3 = 4).
    const float EPS = 0.01f;
    bool allValid = true, noneOut = true, reachOk = true, zOrderRefused = true;
    for (int run = 0; run < 400; run++) {
        Frustum F = makeFrustum(6.2832f * frand(), 1.55f * (2 * frand() - 1), 2200);
        float c[24];
        cyclicCorners(F, c);
        Frustum3 f3;
        if (!f3.build(c)) {
            allValid = false;
            continue;
        }
        for (int i = 0; i < 3000; i++) {
            V3 p = F.sample();
            const float q[3] = {p.x, p.y, p.z};
            // A point, a small box around it, a sphere through it: never outside.
            const float lo[3] = {p.x - 30 * frand(), p.y - 30 * frand(), p.z - 30 * frand()},
                        hi[3] = {p.x + 30 * frand(), p.y + 30 * frand(), p.z + 30 * frand()};
            if (f3.sphereOutside(q, 0, EPS) || f3.boxOutside(lo, hi, EPS)) noneOut = false;
            float r = 1 + 200 * frand();
            const float sc[3] = {p.x + r * 0.5f * (2 * frand() - 1), p.y + r * 0.5f * (2 * frand() - 1),
                                 p.z + r * 0.5f * (2 * frand() - 1)};
            if (f3.sphereOutside(sc, r, EPS)) noneOut = false;
            // Reach: a box that references the object (anywhere within 100 yd).
            const float blo[3] = {sc[0] + 100 * (2 * frand() - 1), sc[1] + 100 * (2 * frand() - 1),
                                  sc[2] + 100 * (2 * frand() - 1)},
                        bhi[3] = {blo[0] + CHUNK, blo[1] + CHUNK, blo[2] + 10};
            float reach = objectReach(sc, r, blo, bhi);
            const float glo[3] = {blo[0] - reach, blo[1] - reach, blo[2] - reach},
                        ghi[3] = {bhi[0] + reach, bhi[1] + reach, bhi[2] + reach};
            if (f3.boxOutside(glo, ghi, EPS)) reachOk = false;
        }
        float z[24];
        F.corners(z); // Z order (- -, + -, - +, + +): not the client's order
        Frustum3 bad;
        if (bad.build(z)) zOrderRefused = false;
    }
    check("3D frustum built from the client's corner order (400 frusta)", allValid);
    check("no frustum point, box or sphere through one is outside", noneOut);
    check("3D reach: a box grown by its objects' reach is never outside", reachOk);
    check("another corner order is refused (nothing culled in 3D)", zOrderRefused);

    // Camera 58 yd above flat ground (z 94), looking straight down, far 2200:
    // ground chunks kept in 2D vs in 3D.
    Frustum F = makeFrustum(1.0f, -1.5707f, 2200);
    F.eye = {-8835, 633, 152};
    float c[24];
    cyclicCorners(F, c);
    Footprint fp;
    Frustum3 f3;
    fp.build(c, MARGIN);
    f3.build(c);
    int in2 = 0, in3 = 0;
    float bx = floorf(F.eye.x / CHUNK) * CHUNK, by = floorf(F.eye.y / CHUNK) * CHUNK;
    for (int gy = -69; gy <= 69; gy++)
        for (int gx = -69; gx <= 69; gx++) {
            float lo[3] = {bx + gx * CHUNK, by + gy * CHUNK, 85}, hi[3] = {lo[0] + CHUNK, lo[1] + CHUNK, 100};
            if (!fp.touches(lo[0], lo[1], hi[0], hi[1])) continue;
            in2++;
            if (!f3.boxOutside(lo, hi, MARGIN3)) in3++;
        }
    printf("    top-down camera 58 yd up, far 2200: %d chunks in 2D, %d in 3D\n", in2, in3);
    check("top-down camera: 3D keeps under 5% of the 2D chunks", in3 * 20 < in2);
}

int main() {
    testFootprint();
    testFrustum3();
    testGridMap();
    testAges();
    testStamp();
    if (g_failures) {
        printf("test_chunkcull: %d FAILED\n", g_failures);
        return 1;
    }
    printf("test_chunkcull: all passed\n");
    return 0;
}
