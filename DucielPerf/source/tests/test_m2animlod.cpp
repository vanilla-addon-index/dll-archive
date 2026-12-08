// Test for the M2 animation LOD rules (src/modules/m2animlod_core.h).
//
// Correction: a fake model tree (root with bones, a child attached to one of its
// bones, the child's own bones) is "animated" the client's way (+0xFC = world x view,
// bone = local x parent, child parent matrix = attachment offset x parent bone) under
// one camera, then the camera and the root's world matrix move. The bones corrected
// with C = inverse(old +0xFC) x new +0xFC must equal a full rebuild with the same
// (old) pose under the new camera, for every bone of the tree.
//
// Also: affine inverse, view test against a 90-degree projection, the schedule (each
// skipped model animated exactly once per k frames, every model animated on screen
// near the camera).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/modules/m2animlod_core.h"

using namespace m2lod;

static int g_failures;
static void check(const char *what, bool ok) {
    printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
    if (!ok) g_failures++;
}

static uint32_t g_seed = 7;
static float frand(float lo, float hi) {
    g_seed = g_seed * 1103515245u + 12345u;
    return lo + (hi - lo) * (float)((g_seed >> 8) & 0xFFFF) / 65535.0f;
}

static void identity(float *m) {
    memset(m, 0, 64);
    m[0] = m[5] = m[10] = m[15] = 1;
}
// Rotation about an axis (Rodrigues), uniform scale s, translation t: row-vector layout.
static void rigid(float *m, float ax, float ay, float az, float ang, float s, float tx, float ty, float tz) {
    float l = sqrtf(ax * ax + ay * ay + az * az);
    ax /= l, ay /= l, az /= l;
    float c = cosf(ang), sn = sinf(ang), t = 1 - c;
    float r[9] = {t * ax * ax + c,      t * ax * ay + sn * az, t * ax * az - sn * ay,
                  t * ax * ay - sn * az, t * ay * ay + c,      t * ay * az + sn * ax,
                  t * ax * az + sn * ay, t * ay * az - sn * ax, t * az * az + c};
    identity(m);
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) m[i * 4 + j] = r[i * 3 + j] * s;
    m[12] = tx, m[13] = ty, m[14] = tz;
}
static void randomRigid(float *m, float scale, float spread) {
    rigid(m, frand(-1, 1), frand(-1, 1), frand(0.1f, 1), frand(-3, 3), scale, frand(-spread, spread),
          frand(-spread, spread), frand(-spread, spread));
}
static float maxDiff(const float *a, const float *b) {
    float d = 0;
    for (int i = 0; i < 16; i++) d = fmaxf(d, fabsf(a[i] - b[i]));
    return d;
}

struct Tree {
    static const int RB = 12, CB = 5;
    float world[16], childWorld[16], attach[16];
    float rootLocal[RB][16], childLocal[CB][16];
    int rootParent[RB], childParent[CB], attachBone;
    // animated state
    float fc[16], bones[RB][16], cfc[16], cbones[CB][16];

    void init() {
        randomRigid(world, frand(0.5f, 3), 200);
        randomRigid(childWorld, 1, 0.5f);
        rigid(attach, 0, 0, 1, 0, 1, frand(-1, 1), frand(-1, 1), frand(0, 2));
        for (int i = 0; i < RB; i++) {
            randomRigid(rootLocal[i], 1, 2);
            rootParent[i] = i == 0 ? -1 : (int)(g_seed % (unsigned)i);
            g_seed = g_seed * 69069u + 1;
        }
        for (int i = 0; i < CB; i++) {
            randomRigid(childLocal[i], 1, 1);
            childParent[i] = i == 0 ? -1 : i - 1;
        }
        attachBone = RB - 1;
    }
    void animate(const float *view) {
        mul(world, view, fc);
        for (int i = 0; i < RB; i++) mul(rootLocal[i], rootParent[i] < 0 ? fc : bones[rootParent[i]], bones[i]);
        float parent[16];
        mul(attach, bones[attachBone], parent);
        mul(childWorld, parent, cfc);
        for (int i = 0; i < CB; i++) mul(childLocal[i], childParent[i] < 0 ? cfc : cbones[childParent[i]], cbones[i]);
    }
};

static void testCorrection() {
    float worst = 0;
    bool allOk = true;
    for (int trial = 0; trial < 200; trial++) {
        Tree t;
        t.init();
        float v0[16], v1[16];
        randomRigid(v0, 1, 300);
        t.animate(v0);
        // Next frame: camera turned / moved, model moved; pose unchanged (skipped).
        randomRigid(v1, 1, 300);
        float w1[16];
        rigid(w1, frand(-1, 1), frand(-1, 1), 1, frand(-0.3f, 0.3f), 1, frand(-3, 3), frand(-3, 3), 0);
        float nw[16];
        mul(t.world, w1, nw);
        memcpy(t.world, nw, 64);
        float newFc[16], c[16];
        mul(t.world, v1, newFc);
        if (!correction(t.fc, newFc, c)) {
            allOk = false;
            continue;
        }
        Tree skipped = t; // the old matrices, corrected
        memcpy(skipped.fc, newFc, 64);
        for (int i = 0; i < Tree::RB; i++) applyInPlace(skipped.bones[i], c);
        applyInPlace(skipped.cfc, c);
        for (int i = 0; i < Tree::CB; i++) applyInPlace(skipped.cbones[i], c);
        Tree full = t;
        full.animate(v1); // what 0x714260 would have built with the same pose
        // Relative error: positions are up to ~500 yards from the camera.
        float e = maxDiff(skipped.fc, full.fc) / 500;
        for (int i = 0; i < Tree::RB; i++) e = fmaxf(e, maxDiff(skipped.bones[i], full.bones[i]) / 500);
        e = fmaxf(e, maxDiff(skipped.cfc, full.cfc) / 500);
        for (int i = 0; i < Tree::CB; i++) e = fmaxf(e, maxDiff(skipped.cbones[i], full.cbones[i]) / 500);
        worst = fmaxf(worst, e);
    }
    char what[96];
    snprintf(what, sizeof what, "corrected tree = rebuilt tree (200 trials, worst rel. %.1e)", worst);
    check(what, allOk && worst < 2e-5f);

    // Repeated skips (camera moving every frame) drift little.
    Tree t;
    t.init();
    float v[16];
    randomRigid(v, 1, 100);
    t.animate(v);
    Tree s = t;
    for (int f = 0; f < 60; f++) {
        float step[16], nv[16];
        rigid(step, 0, 0, 1, 0.05f, 1, frand(-1, 1), frand(-1, 1), 0);
        mul(v, step, nv);
        memcpy(v, nv, 64);
        float newFc[16], c[16];
        mul(s.world, v, newFc);
        correction(s.fc, newFc, c);
        memcpy(s.fc, newFc, 64);
        for (int i = 0; i < Tree::RB; i++) applyInPlace(s.bones[i], c);
    }
    t.animate(v);
    float e = 0;
    for (int i = 0; i < Tree::RB; i++) e = fmaxf(e, maxDiff(s.bones[i], t.bones[i]));
    snprintf(what, sizeof what, "60 skipped frames in a row drift < 0.01 yd (%.1e)", e);
    check(what, e < 0.01f);
}

static void testInverse() {
    float m[16], inv[16], p[16], id[16];
    randomRigid(m, 2.5f, 50);
    identity(id);
    check("affine inverse x matrix = identity", affineInverse(m, inv) && (mul(m, inv, p), maxDiff(p, id) < 1e-5f));
    float z[16];
    memset(z, 0, 64);
    z[15] = 1;
    check("singular matrix refused", !affineInverse(z, inv));
    float proj[16];
    identity(proj);
    proj[11] = 1;
    proj[15] = 0;
    check("projective matrix refused as affine", !affineInverse(proj, inv));
}

static void testView() {
    float p[16];
    memset(p, 0, 64);
    p[0] = 1.0f / tanf(0.785398f) / 1.333f; // 90-degree vertical fov, 4:3
    p[5] = 1.0f / tanf(0.785398f);
    p[10] = 1.0f;
    p[11] = 1.0f;
    p[14] = -1.0f;
    Proj pr = projFrom(p);
    check("perspective projection accepted", pr.valid);
    float bad[16];
    identity(bad);
    check("orthographic / identity projection refused", !projFrom(bad).valid);
    check("ahead in view", sphereInView(0, 0, 50, 1, pr));
    check("behind not in view", !sphereInView(0, 0, -50, 1, pr));
    check("behind but radius reaches the camera: in view", sphereInView(0, 0, -2, 3, pr));
    check("far to the side not in view", !sphereInView(200, 0, 50, 2, pr));
    check("just outside the side, big radius: in view", sphereInView(75, 0, 50, 20, pr));
    check("above the top plane not in view", !sphereInView(0, 80, 50, 2, pr));
}

static void testSchedule() {
    Params p;
    p.near2 = 40 * 40, p.far2 = 80 * 80, p.nearEvery = 2, p.farEvery = 4, p.offscreenEvery = 8;
    bool ok = true;
    for (uint32_t model = 0x10000000; model < 0x10000000 + 500 * 0x1E0; model += 0x1E0) {
        uint32_t ph = phaseOf(model);
        int near = 0, mid = 0, far = 0, off = 0;
        for (uint32_t f = 1000; f < 1000 + 64; f++) {
            near += decide(p, f, ph, 10 * 10, true) == ANIMATE;
            mid += decide(p, f, ph, 50 * 50, true) == ANIMATE;
            far += decide(p, f, ph, 100 * 100, true) == ANIMATE;
            Action a = decide(p, f, ph, 10 * 10, false);
            off += a == ANIMATE;
            if (a == SKIP_LOD) ok = false; // off screen skips are counted as such
        }
        if (near != 64 || mid != 32 || far != 16 || off != 8) ok = false;
    }
    check("near every frame, 2nd / 4th / off-screen 8th exactly", ok);
    // Phases spread: in one frame about a quarter of the far models animate.
    int n = 0;
    for (uint32_t i = 0; i < 4000; i++) n += decide(p, 77, phaseOf(0x20000000 + i * 0x420), 1e6f, true) == ANIMATE;
    check("far models spread over the 4 frames (20-30% per frame)", n > 800 && n < 1200);
    Params q = p;
    q.lod = false, q.offscreen = false;
    bool all = true;
    for (uint32_t f = 0; f < 16; f++) all = all && decide(q, f, 3, 1e6f, false) == ANIMATE;
    check("both parts off: always animate", all);
}

int main() {
    printf("test_m2animlod\n");
    testInverse();
    testCorrection();
    testView();
    testSchedule();
    printf(g_failures ? "FAILED: %d\n" : "all ok\n", g_failures);
    return g_failures ? 1 : 0;
}
