// M2 animation LOD (0.9.65, setting m2animlod, default off). The rules and why the
// matrices stay valid: m2animlod_core.h; measurements and the test list:
// docs/m2-animlod.md.
//
// The three calls of CM2Model 0x714260 for the root models of the world's M2 scene
// are redirected (call rel32, callsite_core.h): 0x7077B6 and 0x707824 (main thread)
// and 0x707662 (0x707600, the job 0x706CD0 runs on another thread when the scene's
// flag [[scene+4]+4] & 4 is set). Attached models (0x71875C), on-demand animation
// (0x714000: bone / attachment queries) and models spawned by particles (0x7191B2)
// keep calling 0x714260 directly: they are always animated.
//
// Per root model, in the scene loop:
//   - not the world scene ([0xC7B298]), not loaded (+0x10), already stamped this
//     frame, or not stamped last frame (its matrices are not last frame's): animate;
//   - the player's, the target's, the pet's (and, with m2animlod_protect_party, the
//     party's) models: animate;
//   - else its new +0xFC (= +0xBC x the view) gives its distance and its view test;
//     m2lod::decide picks animate or skip. A skip needs every attached model that
//     0x714260 would animate to have last frame's stamp too, and an invertible
//     +0xFC; then the tree's view-space matrices get x C and this frame's stamp.
//
// Thread: the job thread calls the same detour; it only reads the scene and writes
// its own model tree (as 0x714260 does). Counters are interlocked.
//
// Lua: DucielPerf_GetM2AnimStats([t]) -> t: on, installed, projValid, animated,
//   skippedLod, skippedOffscreen, protected, fresh (not stamped last frame),
//   fallback (could not skip safely), bonesCorrected, otherThread, sites
//   (call sites redirected, 3 expected), fallbackBones / fallbackChild /
//   fallbackInvert (why a far model could not be skipped: its bone array is not
//   readable, an attached model was not stamped last frame, its +0xFC is not
//   invertible; the first 12 such models are logged with their name), timers.
//   Totals since login (/reload keeps them).
//
// The call sites are redirected only while needed: m2animlod on, or a /dperf wr run
// (DucielPerf_M2AnimTimers(1) / (0) from the addon); otherwise they are put back to
// the client's calls at the next SceneEnd.
//
// Split of wrM2Animate (0.9.65, measuring; main thread, while the frame counters are
// on, with m2animlod on or off): the redirects time the bone calls (0x714260 per root,
// including its attached models), the skip work (view test + correction), the effects
// pass 0x718960 (call 0x707839: lights, ribbons, particles) and the lighting pass
// 0x7192B0 (call 0x70785E). Fields bonesMs / bonesCalls, skipMs / skipCalls,
// effectsMs / effectsCalls, lightMs / lightCalls. What is left of wrM2Animate is
// advance time 0x7074B0, the view setup, the draw-list pass 0x707882.. and, when the
// job thread runs (otherThread > 0), the main thread's wait for it.
// Also timed: advance time per model 0x719370 (call 0x7074D8 in 0x7074B0; advanceMs /
// advanceCalls), the job dispatch 0x706CD0 (call 0x707766; jobStartMs / jobStartCalls)
// and the main thread's wait for the job 0x706D00 (call 0x7077CC; jobWaitMs). What is
// left is mostly the draw-list pass 0x707882..0x708393 (inline code).
//
// m2anim_threads (0.9.66, default 3 workers, at most the CPU count - 1; 0 = the client's job
// thread; docs/m2-animlod.md "N worker threads"). The
// client already animates the roots on two threads: 0x707680 starts its "Model2" job
// thread on 0x707600 (all roots, skipping those already stamped) and the main thread does
// every other root, then waits (0x706D00). With m2anim_threads = N, the job start
// (0x707766) instead hands the scene's root list to N worker threads of our own
// (m2pool_core.h); the main thread's every-other loop (0x7077B6) returns at once that
// frame; at the job wait (0x7077CC) the main thread claims roots like the workers, then
// waits for the ones still running. Each root goes once through the same path as the job
// thread's call (0x707662: m2animlod's skip or 0x714260). Effects 0x718960 and lighting
// 0x7192B0 stay on the main thread (they link models into the scene's shared lists).
// m2anim_threads_check = K: every K-th scene animate (any scene) the roots run on the pool
// without m2animlod skips, then twice more serially on the main thread from the same
// stamps; every model of every tree (the 0x428-byte CM2Model and its bone matrices) is
// compared: parallel vs serial, and serial vs serial (the control).
#include <stdlib.h>
#include <string.h>

#include "../core/core.h"
#include "../core/game.h"
#include "../core/lua.h"
#include "../core/timing.h"
#include "callsite_core.h"
#include "framestats.h"
#include "m2animlod.h"
#include "m2animlod_core.h"
#include "m2pool_core.h"
#include "perf.h"

namespace perf {

namespace {

constexpr uintptr_t ADDR_ANIMATE = 0x714260;
constexpr uintptr_t WORLD_SCENE = 0xC7B298;
constexpr uintptr_t PROJECTION = 0xC7D280; // camera update 0x680BC0 copies the Gx projection here (0x58B090)
constexpr uintptr_t k_sites[3] = {0x7077B6, 0x707824, 0x707662};

// CM2Model
constexpr uint32_t M_DRAW = 0x50, M_LIGHT = 0x17C, M_SHOWN = 0x1D8; // per-frame fields of attached models
constexpr uint32_t M_LOADED = 0x10, M_SCENE = 0x2C, M_SHARED = 0x30, M_STAMP = 0x40, M_DIST2 = 0x84,
                   M_BONES = 0x94, M_WORLD = 0xBC, M_FC = 0xFC, M_ATTACH_STATE = 0x1C8, M_PARENT = 0x1CC,
                   M_ATTACH_INDEX = 0x1D4, M_CHILDREN = 0x1DC, M_NEXT_CHILD = 0x1E4;
constexpr uint32_t SHARED_HEADER = 0x130;                 // CM2Shared -> M2 header (offsets fixed up)
constexpr uint32_t H_BONES = 0x34, H_RADIUS = 0xCC;      // header: bone count, bounding sphere radius
constexpr uint32_t S_FRAME = 0x10;                        // CM2Scene frame number (0x707696)
constexpr uint32_t UNIT_MODEL = 0xD8, UNIT_MODEL2 = 0xDC; // CGUnit_C models (0x607E2F: +0xDC, else +0xD8)
constexpr uint32_t MAX_BONES = 1024;
constexpr int MAX_DEPTH = 6;

typedef void(__fastcall *AnimFn)(uint32_t model, uint32_t edx, const float *parent, const float *scale,
                                 const float *pos, float sf);
AnimFn o_anim[3];
typedef void(__fastcall *ThisFn)(uint32_t model, uint32_t edx);
ThisFn o_effects, o_light;
constexpr uintptr_t SITE_EFFECTS = 0x707839, ADDR_EFFECTS = 0x718960;
constexpr uintptr_t SITE_LIGHT = 0x70785E, ADDR_LIGHT = 0x7192B0;
constexpr uintptr_t SITE_ADVANCE = 0x7074D8, ADDR_ADVANCE = 0x719370; // __thiscall(model, time), ret 4
constexpr uintptr_t SITE_JOBSTART = 0x707766, ADDR_JOBSTART = 0x706CD0; // __thiscall(job, fn, arg), ret 8
constexpr uintptr_t SITE_JOBWAIT = 0x7077CC, ADDR_JOBWAIT = 0x706D00;   // __thiscall(job)
typedef void(__fastcall *AdvanceFn)(uint32_t model, uint32_t edx, uint32_t time);
typedef void(__fastcall *JobStartFn)(uint32_t job, uint32_t edx, uint32_t fn, uint32_t arg);
AdvanceFn o_advance;
JobStartFn o_jobStart;
ThisFn o_jobWait;

// Main-thread timing of the parts (ticks, calls); only read by the Lua stats.
struct Part {
    int64_t ticks;
    uint64_t calls;
} g_bones, g_skip, g_effects, g_light, g_advance, g_jobStart, g_jobWait;
inline bool timed() { return fstats::g_counting && timing::threadId() == fstats::g_main_tid; }
inline void addPart(Part &p, int64_t t0) {
    p.ticks += timing::now() - t0;
    p.calls++;
}

template <class T> inline T &at(uint32_t base, uint32_t off) { return *(T *)(uintptr_t)(base + off); }

volatile bool g_on;      // live switch
bool g_installed, g_failed, g_configRead;
int g_sites;
DWORD g_mainTid;
m2lod::Params g_p;
bool g_protectParty = true;
// Root models never skipped, refreshed at SceneEnd on the main thread (compared only).
volatile uint32_t g_protect[16];

// 1.0: per-root counters, one block per thread (the main thread, each m2anim_threads worker),
// each on its own cache lines and added to without a lock; luaStats sums the blocks. They
// were one shared block of InterlockedExchangeAdd64 (a lock cmpxchg8b loop on x86) taken
// once or twice per root model by every thread at once. Threads beyond STAT_SLOTS share the
// last block with locked adds. A reader may see a 64-bit count torn only while its low word
// carries (once per 2^32 adds): stats only.
struct alignas(64) Stats {
    uint64_t animated, skippedLod, skippedOffscreen, prot, fresh, fallback, bones, other;
    uint64_t fbBones, fbChild, fbInvert;
};
constexpr LONG STAT_SLOTS = 16;
Stats g_stSlot[STAT_SLOTS + 1];
volatile LONG g_stUsed;
thread_local Stats *t_st;
thread_local bool t_stShared;
Stats &claimStats() {
    const LONG i = InterlockedIncrement(&g_stUsed) - 1;
    t_stShared = i >= STAT_SLOTS;
    t_st = &g_stSlot[t_stShared ? STAT_SLOTS : i];
    return *t_st;
}
inline Stats &st() { return t_st ? *t_st : claimStats(); }
// The count `field` of this thread's block.
inline void inc(uint64_t Stats::*field, uint64_t n = 1) {
    Stats &s = st();
    if (t_stShared) InterlockedExchangeAdd64((volatile LONG64 *)&(s.*field), (LONG64)n);
    else s.*field += n;
}
uint64_t statTotal(uint64_t Stats::*field) {
    uint64_t t = 0;
    for (const Stats &s : g_stSlot) t += *(const volatile uint64_t *)&(s.*field);
    return t;
}
inline void inc(volatile LONG64 &v, LONG64 n = 1) { InterlockedExchangeAdd64(&v, n); } // g_mt: per frame, not per root

bool isProtected(uint32_t m) {
    for (uint32_t p : g_protect)
        if (p && p == m) return true;
    return false;
}

// Does 0x714260 animate this child from its parent? (0x718657..0x718689)
inline bool animatedChild(uint32_t parent, uint32_t child) {
    uint32_t idx = at<uint32_t>(child, M_ATTACH_INDEX);
    if (idx == 0xFFFF) return false;
    uint32_t att = at<uint32_t>(parent, M_ATTACH_STATE);
    return att && at<uint8_t>(att, idx * 0x20 + 0xC) != 0;
}

uint32_t boneCount(uint32_t m) {
    uint32_t shared = at<uint32_t>(m, M_SHARED);
    if (!wow::isValidPtr(shared)) return 0xFFFFFFFF;
    uint32_t h = at<uint32_t>(shared, SHARED_HEADER);
    if (!wow::isValidPtr(h)) return 0xFFFFFFFF;
    uint32_t n = at<uint32_t>(h, H_BONES);
    if (n && !wow::isValidPtr(at<uint32_t>(m, M_BONES))) return 0xFFFFFFFF;
    return n > MAX_BONES ? 0xFFFFFFFF : n;
}

// Every model of the tree that 0x714260 would animate has last frame's matrices.
enum NotReady { READY, NR_BONES, NR_CHILD };
struct NotReadyInfo {
    uint32_t model, stamp; // the model that failed (root or attached) and its stamp
};
NotReady treeReady(uint32_t m, uint32_t frame, int depth, NotReadyInfo *why) {
    why->model = m;
    why->stamp = at<uint32_t>(m, M_STAMP);
    if (depth > MAX_DEPTH || boneCount(m) == 0xFFFFFFFF) return NR_BONES;
    if (!at<uint32_t>(m, M_ATTACH_STATE)) return READY;
    for (uint32_t c = at<uint32_t>(m, M_CHILDREN), n = 0; c; c = at<uint32_t>(c, M_NEXT_CHILD)) {
        if (!wow::isValidPtr(c) || ++n > 64) return NR_BONES;
        if (!animatedChild(m, c) || !at<uint32_t>(c, M_LOADED)) continue; // 0x714260 skips it too
        uint32_t s = at<uint32_t>(c, M_STAMP);
        if (s != frame - 1 && s != frame) {
            why->model = c;
            why->stamp = s;
            return NR_CHILD;
        }
        NotReady r = treeReady(c, frame, depth + 1, why);
        if (r != READY) return r;
    }
    return READY;
}

// The model's name from its M2 header (+0x8 length, +0xC text), for the log.
void modelName(uint32_t m, char *out, size_t n) {
    out[0] = 0;
    uint32_t shared = at<uint32_t>(m, M_SHARED);
    if (!wow::isValidPtr(shared)) return;
    uint32_t h = at<uint32_t>(shared, SHARED_HEADER);
    if (!wow::isValidPtr(h)) return;
    uint32_t len = at<uint32_t>(h, 0x8), txt = at<uint32_t>(h, 0xC);
    if (!wow::isValidPtr(txt) || len == 0 || len > 256) return;
    size_t k = 0;
    for (; k + 1 < n && k < len; k++) {
        char c = *(const char *)(uintptr_t)(txt + k);
        if (!c) break;
        out[k] = (c >= 32 && c < 127) ? c : '?';
    }
    out[k] = 0;
}

// The first 12 distinct models that could not be skipped, with why (main thread only).
uint32_t g_fbLogged[12];
int g_fbLogCount;
void logFallback(uint32_t m, const char *reason, const NotReadyInfo &why, uint32_t frame, float dist2) {
    if (g_fbLogCount >= 12 || timing::threadId() != g_mainTid) return;
    for (int i = 0; i < g_fbLogCount; i++)
        if (g_fbLogged[i] == m) return;
    g_fbLogged[g_fbLogCount++] = m;
    char name[64], cname[64];
    modelName(m, name, sizeof name);
    modelName(why.model, cname, sizeof cname);
    const float *fc = &at<float>(m, M_FC);
    LOG("m2animlod: not skipped (%s): model %08X '%s' at %.0f yd, %u bones; %s %08X '%s' stamp %u (frame %u); "
        "+0xFC row lengths %.3g %.3g %.3g, last column %.3g %.3g %.3g %.3g",
        reason, (unsigned)m, name, sqrtf(dist2), boneCount(m), why.model == m ? "root" : "attached",
        (unsigned)why.model, cname, (unsigned)why.stamp, (unsigned)frame,
        sqrtf(fc[0] * fc[0] + fc[1] * fc[1] + fc[2] * fc[2]), sqrtf(fc[4] * fc[4] + fc[5] * fc[5] + fc[6] * fc[6]),
        sqrtf(fc[8] * fc[8] + fc[9] * fc[9] + fc[10] * fc[10]), fc[3], fc[7], fc[11], fc[15]);
}

uint32_t correctBones(uint32_t m, const float *c) {
    uint32_t n = boneCount(m);
    if (n == 0xFFFFFFFF) return 0;
    float *b = (float *)(uintptr_t)at<uint32_t>(m, M_BONES);
    for (uint32_t i = 0; i < n; i++) m2lod::applyInPlace(b + i * 16, c);
    return n;
}

inline void setDist2(uint32_t m) { // 0x7143A0..0x7143E2
    uint32_t parent = at<uint32_t>(m, M_PARENT);
    if (parent && !(at<uint8_t>(parent, 4) & 1)) {
        at<float>(m, M_DIST2) = at<float>(parent, M_DIST2);
    } else {
        const float *t = &at<float>(m, M_FC + 0x30);
        at<float>(m, M_DIST2) = t[0] * t[0] + t[1] * t[1] + t[2] * t[2];
    }
}

// Children of an already corrected model: x C, stamped.
uint32_t correctChildren(uint32_t m, const float *c, uint32_t frame, int depth) {
    if (depth > MAX_DEPTH || !at<uint32_t>(m, M_ATTACH_STATE)) return 0;
    uint32_t bones = 0;
    for (uint32_t ch = at<uint32_t>(m, M_CHILDREN); ch; ch = at<uint32_t>(ch, M_NEXT_CHILD)) {
        if (!animatedChild(m, ch) || !at<uint32_t>(ch, M_LOADED) || at<uint32_t>(ch, M_STAMP) == frame) continue;
        // 0x71429E..0x7142C1, the start of 0x714260 for an attached model: its draw flag
        // +0x50 (parent's flag and its own +0x1D8) and +0x17C from the parent. The draw-list
        // pass clears +0x50 on every model each frame (0x7078AB); roots get it back from
        // their owner (0x710C50), attached models only here: without it they are not drawn.
        uint32_t p = at<uint32_t>(ch, M_PARENT);
        if (p) {
            at<uint32_t>(ch, M_DRAW) = (at<uint32_t>(p, M_DRAW) && at<uint32_t>(ch, M_SHOWN)) ? 1 : 0;
            at<uint32_t>(ch, M_LIGHT) = at<uint32_t>(p, M_LIGHT);
        }
        m2lod::applyInPlace(&at<float>(ch, M_FC), c);
        setDist2(ch);
        bones += correctBones(ch, c);
        at<uint32_t>(ch, M_STAMP) = frame;
        bones += correctChildren(ch, c, frame, depth + 1);
    }
    return bones;
}

// True: skipped (the tree is corrected and stamped). False: the caller animates.
bool trySkip(uint32_t m, const float *parent) {
    if (!at<uint32_t>(m, M_LOADED) || at<uint32_t>(m, M_PARENT)) return false;
    uint32_t scene = at<uint32_t>(m, M_SCENE);
    if (!scene || scene != *(const uint32_t *)WORLD_SCENE) return false;
    const uint32_t frame = at<uint32_t>(scene, S_FRAME);
    const uint32_t stamp = at<uint32_t>(m, M_STAMP);
    if (stamp == frame) return false; // 0x714260 returns at once
    if (stamp != frame - 1) {
        inc(&Stats::fresh);
        return false;
    }
    if (isProtected(m)) {
        inc(&Stats::prot);
        return false;
    }
    float fc[16];
    m2lod::mul(&at<float>(m, M_WORLD), parent, fc);
    const float dist2 = fc[12] * fc[12] + fc[13] * fc[13] + fc[14] * fc[14];
    bool inView = true;
    m2lod::Proj proj = m2lod::projFrom((const float *)PROJECTION);
    if (g_p.offscreen && proj.valid) {
        uint32_t h = at<uint32_t>(at<uint32_t>(m, M_SHARED), SHARED_HEADER);
        float r = wow::isValidPtr(h) ? at<float>(h, H_RADIUS) : 0.0f;
        if (!(r >= 0.0f && r < 2000.0f)) r = 0.0f;
        r = r * m2lod::maxScale(fc) * g_p.radiusScale;
        if (r < g_p.minRadius) r = g_p.minRadius;
        inView = m2lod::sphereInView(fc[12], fc[13], fc[14], r, proj);
    }
    m2lod::Action a = m2lod::decide(g_p, frame, m2lod::phaseOf(m), dist2, inView);
    if (a == m2lod::ANIMATE) return false;
    float c[16];
    NotReadyInfo why;
    NotReady nr = treeReady(m, frame, 0, &why);
    if (nr != READY) {
        inc(&Stats::fallback);
        inc(nr == NR_CHILD ? &Stats::fbChild : &Stats::fbBones);
        logFallback(m, nr == NR_CHILD ? "attached model not stamped last frame" : "bone array not readable", why,
                    frame, dist2);
        return false;
    }
    if (!m2lod::correction(&at<float>(m, M_FC), fc, c)) {
        inc(&Stats::fallback);
        inc(&Stats::fbInvert);
        logFallback(m, "+0xFC not invertible", why, frame, dist2);
        return false;
    }
    uint32_t bones = correctBones(m, c);
    memcpy(&at<float>(m, M_FC), fc, sizeof fc);
    at<float>(m, M_DIST2) = dist2;
    at<uint32_t>(m, M_STAMP) = frame;
    bones += correctChildren(m, c, frame, 1);
    inc(&Stats::bones, bones);
    inc(a == m2lod::SKIP_LOD ? &Stats::skippedLod : &Stats::skippedOffscreen);
    return true;
}


// m2anim_threads state (main thread unless noted).
m2pool::Pool g_pool;
int g_mtWant;               // workers wanted (cfg m2anim_threads, DucielPerf_M2AnimThreads)
volatile bool g_mtOn;       // the pool takes the roots (workers running, job sites redirected)
volatile bool g_mtFrame;    // this frame's roots are on the pool (job start .. job wait)
volatile bool g_checkFrame; // check frame: no m2animlod skip (read by the workers too)
int g_checkEvery;           // cfg m2anim_threads_check (0 = off)
uint32_t g_checkCount;
bool g_loggedNoJob, g_loggedTooMany;
constexpr LONG MAX_ROOTS = 8192;
uint32_t g_roots[MAX_ROOTS];
LONG g_rootCount;
const float *g_mtParent; // scene + 0x9C of the frame on the pool
struct MtStats {
    volatile LONG64 frames, mainRoots, cancelled, tooMany, noJob;
    volatile LONG64 checkFrames, checkModels, checkBytes, diffPar, diffSerial, diffParBytes, diffSerialBytes;
} g_mt;

inline AnimFn animTarget(int i) { return o_anim[i] ? o_anim[i] : (AnimFn)ADDR_ANIMATE; }

inline void endPart(Part &p, fstats::Counter c, int64_t t0) {
    fstats::add(c, 1, 0, t0);
    addPart(p, t0);
}

// One root model: m2animlod's skip, else the call the site pointed to (0x714260).
void animRoot(int i, uint32_t m, const float *parent, const float *scale, const float *pos, float sf) {
    const int64_t t0 = timed() ? timing::now() : 0;
    if (timing::threadId() != g_mainTid) inc(&Stats::other);
    if (g_on && !g_checkFrame) {
        if (trySkip(m, parent)) {
            if (t0) endPart(g_skip, fstats::M2_SKIP, t0);
            return;
        }
        inc(&Stats::animated);
    }
    animTarget(i)(m, 0, parent, scale, pos, sf);
    if (t0) endPart(g_bones, fstats::M2_BONES, t0);
}

template <int I>
void __fastcall animDetour(uint32_t m, uint32_t, const float *parent, const float *scale, const float *pos, float sf) {
    if (I == 0 && g_mtFrame) return; // the main thread's every-other loop: this frame's roots are on the pool
    if (I == 1 && g_mtOn && !g_loggedNoJob) {
        g_loggedNoJob = true; // 0x707824 runs only without the client's job ([[scene+4]+4] & 4 clear)
        LOG("m2anim_threads: the client's M2 job is off (M2UseThreads 0 or one CPU): roots stay on the main thread");
    }
    animRoot(I, m, parent, scale, pos, sf);
}

// A root on a pool thread (or the main thread helping): the job thread's call 0x707662.
void poolItem(void *parent, uint32_t m) {
    float scale[3] = {1.0f, 1.0f, 1.0f}, pos[3] = {0.0f, 0.0f, 0.0f};
    animRoot(2, m, (const float *)parent, scale, pos, 1.0f);
}

// The scene's root models in the client's order (0x707600's walk: +0x20, then +0x48).
bool buildRoots(uint32_t scene) {
    LONG n = 0;
    for (uint32_t m = at<uint32_t>(scene, 0x20); m; m = at<uint32_t>(m, 0x48)) {
        if (at<uint32_t>(m, M_PARENT)) continue;
        if (n == MAX_ROOTS) {
            inc(g_mt.tooMany);
            if (!g_loggedTooMany) {
                g_loggedTooMany = true;
                LOG("m2anim_threads: more than %ld root models in a scene: that frame on the client's job", MAX_ROOTS);
            }
            return false;
        }
        g_roots[n++] = m;
    }
    g_rootCount = n;
    return true;
}

// ---- Check mode: the pool's results against serial runs of the same frame ----
constexpr uint32_t MODEL_SIZE = 0x428; // CM2Model (allocated at 0x7073A0, constructor 0x70DD70)
struct TreeModel {
    uint32_t model, stamp, bones; // stamp before the frame's animate; bone count
};
TreeModel *g_tree;
uint32_t g_treeN, g_treeCap;
uint8_t *g_snap;
size_t g_snapSize, g_snapCap;
int g_checkLogged;

void treeAdd(uint32_t m, int depth) {
    if (g_treeN == g_treeCap) {
        uint32_t cap = g_treeCap ? g_treeCap * 2 : 1024;
        TreeModel *t = (TreeModel *)realloc(g_tree, cap * sizeof(TreeModel));
        if (!t) return;
        g_tree = t;
        g_treeCap = cap;
    }
    uint32_t nb = boneCount(m);
    g_tree[g_treeN++] = {m, at<uint32_t>(m, M_STAMP), nb == 0xFFFFFFFF ? 0 : nb};
    if (depth >= MAX_DEPTH || !at<uint32_t>(m, M_ATTACH_STATE)) return;
    int k = 0;
    for (uint32_t c = at<uint32_t>(m, M_CHILDREN); c && wow::isValidPtr(c) && ++k <= 64; c = at<uint32_t>(c, M_NEXT_CHILD))
        treeAdd(c, depth + 1);
}

// Every model of every root's tree with its stamp, before the animate.
void checkBegin() {
    g_treeN = 0;
    for (LONG i = 0; i < g_rootCount; i++) treeAdd(g_roots[i], 0);
}

size_t snapNeed() {
    size_t n = 0;
    for (uint32_t i = 0; i < g_treeN; i++) n += MODEL_SIZE + (size_t)g_tree[i].bones * 64;
    return n;
}
bool snapshot() {
    size_t need = snapNeed();
    if (need > g_snapCap) {
        uint8_t *s = (uint8_t *)realloc(g_snap, need);
        if (!s) return false;
        g_snap = s;
        g_snapCap = need;
    }
    uint8_t *p = g_snap;
    for (uint32_t i = 0; i < g_treeN; i++) {
        memcpy(p, (const void *)(uintptr_t)g_tree[i].model, MODEL_SIZE);
        p += MODEL_SIZE;
        if (g_tree[i].bones) {
            memcpy(p, (const void *)(uintptr_t)at<uint32_t>(g_tree[i].model, M_BONES), g_tree[i].bones * 64);
            p += g_tree[i].bones * 64;
        }
    }
    g_snapSize = need;
    return true;
}

// Compares the models with the snapshot; returns the models that differ.
uint32_t compareSnap(const char *what, volatile LONG64 &bytesOut) {
    uint32_t models = 0;
    const uint8_t *p = g_snap;
    for (uint32_t i = 0; i < g_treeN; i++) {
        const TreeModel &t = g_tree[i];
        const uint8_t *cur = (const uint8_t *)(uintptr_t)t.model;
        const uint8_t *bones = (const uint8_t *)(uintptr_t)at<uint32_t>(t.model, M_BONES);
        uint32_t diff = 0, first = 0xFFFFFFFF;
        for (uint32_t k = 0; k < MODEL_SIZE; k++)
            if (cur[k] != p[k]) {
                if (first == 0xFFFFFFFF) first = k;
                diff++;
            }
        for (uint32_t k = 0; k < t.bones * 64; k++)
            if (bones[k] != p[MODEL_SIZE + k]) {
                if (first == 0xFFFFFFFF) first = MODEL_SIZE + k;
                diff++;
            }
        if (diff) {
            models++;
            inc(bytesOut, diff);
            if (g_checkLogged < 16) {
                g_checkLogged++;
                char name[64];
                modelName(t.model, name, sizeof name);
                uint32_t off = first & ~3u, a, b;
                bool inBones = first >= MODEL_SIZE;
                const uint8_t *now = inBones ? bones + (off - MODEL_SIZE) : cur + off;
                memcpy(&a, p + off, 4);
                memcpy(&b, now, 4);
                float fa, fb;
                memcpy(&fa, &a, 4);
                memcpy(&fb, &b, 4);
                LOG("m2anim_threads check: %s differ: model %08X '%s' (%s, %u bones): %u bytes, first at %s +0x%X: "
                    "%08X (%g) vs %08X (%g)",
                    what, (unsigned)t.model, name, at<uint32_t>(t.model, M_PARENT) ? "attached" : "root", t.bones,
                    diff, inBones ? "bone matrices" : "CM2Model", inBones ? off - MODEL_SIZE : off, a, fa, b, fb);
            }
        }
        p += MODEL_SIZE + (size_t)t.bones * 64;
    }
    return models;
}

void restoreStamps() {
    for (uint32_t i = 0; i < g_treeN; i++) at<uint32_t>(g_tree[i].model, M_STAMP) = g_tree[i].stamp;
}
void serialPass(const float *parent) {
    float scale[3] = {1.0f, 1.0f, 1.0f}, pos[3] = {0.0f, 0.0f, 0.0f};
    for (LONG i = 0; i < g_rootCount; i++) animTarget(2)(g_roots[i], 0, parent, scale, pos, 1.0f);
}

// After the pool's pass (joined): serial pass B from the same stamps vs the pool's, then
// serial pass C vs B (the control: what a second serial run changes by itself). The game
// keeps C's results (the client's serial ones).
void checkEnd(const float *parent) {
    if (!snapshot()) return;
    restoreStamps();
    serialPass(parent);
    uint32_t dPar = compareSnap("pool vs serial", g_mt.diffParBytes);
    if (!snapshot()) return;
    restoreStamps();
    serialPass(parent);
    uint32_t dSer = compareSnap("serial vs serial (control)", g_mt.diffSerialBytes);
    inc(g_mt.checkFrames);
    inc(g_mt.checkModels, g_treeN);
    inc(g_mt.checkBytes, (LONG64)g_snapSize);
    inc(g_mt.diffPar, dPar);
    inc(g_mt.diffSerial, dSer);
    if (g_mt.checkFrames <= 3 || dPar || dSer)
        LOG("m2anim_threads check %lld: %ld roots, %u models, %u KB compared: %u differ pool vs serial, %u serial vs "
            "serial",
            (long long)g_mt.checkFrames, g_rootCount, g_treeN, (unsigned)(g_snapSize / 1024), dPar, dSer);
}

void __fastcall effectsDetour(uint32_t m, uint32_t) {
    const int64_t t0 = timed() ? timing::now() : 0;
    o_effects(m, 0);
    if (t0) endPart(g_effects, fstats::M2_EFFECTS, t0);
}
void __fastcall lightDetour(uint32_t m, uint32_t) {
    const int64_t t0 = timed() ? timing::now() : 0;
    o_light(m, 0);
    if (t0) addPart(g_light, t0);
}

void __fastcall advanceDetour(uint32_t m, uint32_t, uint32_t time) {
    const int64_t t0 = timed() ? timing::now() : 0;
    o_advance(m, 0, time);
    if (t0) addPart(g_advance, t0);
}
constexpr uintptr_t ADDR_JOBFN = 0x707600; // the client's job: 0x714260 on every root of the scene

void __fastcall jobStartDetour(uint32_t job, uint32_t, uint32_t fn, uint32_t arg) {
    const int64_t t0 = timed() ? timing::now() : 0;
    if (g_mtOn && fn == ADDR_JOBFN && arg && buildRoots(arg)) {
        // The client's job thread is not started this frame; the pool takes every root.
        g_checkFrame = false;
        if (g_checkEvery && ++g_checkCount >= (uint32_t)g_checkEvery) {
            g_checkCount = 0;
            g_checkFrame = true;
            checkBegin();
        }
        g_mtParent = (const float *)(uintptr_t)(arg + 0x9C); // the view matrix 0x707680 just built
        g_mtFrame = true;
        g_pool.dispatch(g_roots, g_rootCount, &poolItem, (void *)g_mtParent);
        inc(g_mt.frames);
    } else {
        o_jobStart(job, 0, fn, arg);
    }
    if (t0) addPart(g_jobStart, t0);
}
void __fastcall jobWaitDetour(uint32_t job, uint32_t) {
    if (g_mtFrame) {
        // The main thread's share: roots until none is left (timed per root as bones / skip).
        inc(g_mt.mainRoots, g_pool.help());
        const int64_t t0 = timed() ? timing::now() : 0;
        inc(g_mt.cancelled, g_pool.join());
        if (t0) endPart(g_jobWait, fstats::M2_JOBWAIT, t0);
        g_mtFrame = false;
        if (g_checkFrame) {
            checkEnd(g_mtParent);
            g_checkFrame = false;
        }
        return;
    }
    const int64_t t0 = timed() ? timing::now() : 0;
    o_jobWait(job, 0);
    if (t0) endPart(g_jobWait, fstats::M2_JOBWAIT, t0);
}

// One extra timed call site; false (logged) when the bytes are not the expected call.
bool timeSite(uintptr_t site, uintptr_t target, uintptr_t detour, ThisFn *orig, const char *name) {
    uintptr_t o = 0;
    callsite::Result r = callsite::set((uint8_t *)site, site, true, target, detour, &o, write_code);
    if (r == callsite::NOT_A_CALL) {
        LOG("m2animlod: %s call site 0x%06X is not a call; not timed", name, (unsigned)site);
        return false;
    }
    *orig = (ThisFn)o;
    return true;
}
const uintptr_t k_detours[3] = {(uintptr_t)&animDetour<0>, (uintptr_t)&animDetour<1>, (uintptr_t)&animDetour<2>};

// Between frames (SceneEnd): no animate loop is running, the job thread is idle.
bool installSites() {
    for (int i = 0; i < 3; i++) {
        uintptr_t orig = 0;
        callsite::Result r = callsite::set((uint8_t *)k_sites[i], k_sites[i], true, ADDR_ANIMATE, k_detours[i], &orig,
                                           write_code);
        if (r == callsite::NOT_A_CALL) {
            const uint8_t *b = (const uint8_t *)k_sites[i];
            LOG("m2animlod: call site 0x%06X has %02X %02X %02X %02X %02X, expected E8 call 0x714260; not redirected",
                (unsigned)k_sites[i], b[0], b[1], b[2], b[3], b[4]);
            continue;
        }
        o_anim[i] = (AnimFn)orig;
        if (r == callsite::CHAINED)
            LOG("m2animlod: call at 0x%06X already pointed to 0x%08X (another DLL); chained", (unsigned)k_sites[i],
                (unsigned)orig);
        g_sites++;
    }
    timeSite(SITE_JOBWAIT, ADDR_JOBWAIT, (uintptr_t)&jobWaitDetour, &o_jobWait, "job wait");
    // Same helper for the other signatures: it only stores the original target.
    timeSite(SITE_JOBSTART, ADDR_JOBSTART, (uintptr_t)&jobStartDetour, (ThisFn *)&o_jobStart, "job start");
    // effects, lighting, advance time: only timed, in only while the frame counters are on (setTimeSites).
    // The two main-thread sites are required; without the job site its models are just never skipped.
    return o_anim[0] && o_anim[1];
}

// 1.0: the three call sites that are only timed (effects, lighting, advance time: per model
// per frame) are redirected only while the frame counters are on; SceneEnd follows
// fstats::g_counting. They were redirected whenever the sites were (m2animlod or the pool
// on, the default), paying a jump through a stub per model per frame for nothing.
bool g_timeSites;        // the three are ours
bool g_timeSitesRefused; // another DLL redirected one on top of ours: they stay
void setTimeSites(bool on) {
    if (on == g_timeSites || (!on && g_timeSitesRefused)) return;
    if (on) {
        timeSite(SITE_EFFECTS, ADDR_EFFECTS, (uintptr_t)&effectsDetour, &o_effects, "effects");
        timeSite(SITE_LIGHT, ADDR_LIGHT, (uintptr_t)&lightDetour, &o_light, "lighting");
        timeSite(SITE_ADVANCE, ADDR_ADVANCE, (uintptr_t)&advanceDetour, (ThisFn *)&o_advance, "advance time");
        g_timeSites = true;
        return;
    }
    struct S {
        uintptr_t site, target, detour, orig;
    } sites[3] = {
        {SITE_EFFECTS, ADDR_EFFECTS, (uintptr_t)&effectsDetour, (uintptr_t)o_effects},
        {SITE_LIGHT, ADDR_LIGHT, (uintptr_t)&lightDetour, (uintptr_t)o_light},
        {SITE_ADVANCE, ADDR_ADVANCE, (uintptr_t)&advanceDetour, (uintptr_t)o_advance},
    };
    for (const S &x : sites)
        if (x.orig && callsite::check((const uint8_t *)x.site, x.site, x.target, x.detour) != callsite::OURS) {
            LOG("m2animlod: timed call at 0x%06X was redirected again by something else; the timed calls stay",
                (unsigned)x.site);
            g_timeSitesRefused = true;
            return;
        }
    for (S &x : sites)
        if (x.orig) callsite::set((uint8_t *)x.site, x.site, false, x.target, x.detour, &x.orig, write_code);
    g_timeSites = false; // o_effects / o_light / o_advance stay valid: a late call still reaches the client
}

// Puts every redirected call back (SceneEnd). False when another DLL redirected one on
// top of ours: then all stay (the detours call through when m2animlod is off).
bool removeSites() {
    struct S {
        uintptr_t site, target, detour, orig;
    } sites[8] = {
        {k_sites[0], ADDR_ANIMATE, k_detours[0], (uintptr_t)o_anim[0]},
        {k_sites[1], ADDR_ANIMATE, k_detours[1], (uintptr_t)o_anim[1]},
        {k_sites[2], ADDR_ANIMATE, k_detours[2], (uintptr_t)o_anim[2]},
        {SITE_EFFECTS, ADDR_EFFECTS, (uintptr_t)&effectsDetour, g_timeSites ? (uintptr_t)o_effects : 0},
        {SITE_LIGHT, ADDR_LIGHT, (uintptr_t)&lightDetour, g_timeSites ? (uintptr_t)o_light : 0},
        {SITE_JOBWAIT, ADDR_JOBWAIT, (uintptr_t)&jobWaitDetour, (uintptr_t)o_jobWait},
        {SITE_ADVANCE, ADDR_ADVANCE, (uintptr_t)&advanceDetour, g_timeSites ? (uintptr_t)o_advance : 0},
        {SITE_JOBSTART, ADDR_JOBSTART, (uintptr_t)&jobStartDetour, (uintptr_t)o_jobStart},
    };
    for (const S &x : sites)
        if (x.orig && callsite::check((const uint8_t *)x.site, x.site, x.target, x.detour) != callsite::OURS) {
            LOG("m2animlod: call at 0x%06X was redirected again by something else; all redirects stay",
                (unsigned)x.site);
            return false;
        }
    for (S &x : sites) {
        if (!x.orig) continue;
        callsite::set((uint8_t *)x.site, x.site, false, x.target, x.detour, &x.orig, write_code);
    }
    g_timeSites = false;
    return true;
}

void readConfig() {
    auto yards2 = [](const char *k, int def) {
        int y = config_int(k, def);
        if (y < 0) y = 0;
        if (y > 2000) y = 2000;
        return (float)y * (float)y;
    };
    auto every = [](const char *k, int def) {
        int v = config_int(k, def);
        return v < 1 ? 1 : v > 16 ? 16 : v;
    };
    m2lod::Params p;
    p.lod = config_int("m2animlod_lod", 1) != 0;
    p.offscreen = config_int("m2animlod_offscreen", 1) != 0;
    p.near2 = yards2("m2animlod_near", 40);
    p.far2 = yards2("m2animlod_far", 80);
    p.nearEvery = every("m2animlod_near_every", 2);
    p.farEvery = every("m2animlod_far_every", 4);
    p.offscreenEvery = every("m2animlod_offscreen_every", 8);
    int r = config_int("m2animlod_min_radius", 3);
    p.minRadius = (float)(r < 0 ? 0 : r > 100 ? 100 : r);
    int pct = config_int("m2animlod_radius_pct", 150);
    p.radiusScale = (float)(pct < 100 ? 100 : pct > 1000 ? 1000 : pct) / 100.0f;
    g_p = p;
    g_protectParty = config_int("m2animlod_protect_party", 1) != 0;
    LOG("m2animlod: lod %d (beyond %d yd every %d, beyond %d yd every %d), offscreen %d (every %d), radius x%.2f "
        "min %.0f, protect party %d",
        p.lod, (int)sqrtf(p.near2), p.nearEvery, (int)sqrtf(p.far2), p.farEvery, p.offscreen, p.offscreenEvery,
        p.radiusScale, p.minRadius, g_protectParty);
}

void addUnit(int &n, uint64_t guid) {
    if (!guid || n + 2 > 16) return;
    uint32_t u = wow::getObjectByGUID(guid);
    if (!u) return;
    g_protect[n++] = at<uint32_t>(u, UNIT_MODEL);
    g_protect[n++] = at<uint32_t>(u, UNIT_MODEL2);
}

void refreshProtected() {
    int n = 0;
    if (wow::isInGame()) {
        addUnit(n, wow::getPlayerGUID());
        addUnit(n, wow::unitGUID("target"));
        addUnit(n, wow::unitGUID("pet"));
        if (g_protectParty)
            for (int i = 0; i < 4; i++) addUnit(n, wow::readGUID(addr::PARTY_MEMBER_GUIDS + i * 8));
    }
    for (int i = n; i < 16; i++) g_protect[i] = 0;
}

using lua::setField;

int __fastcall luaStats(lua_State L) {
    lua::statsTable(L);
    setField(L, 1, "on", g_on ? 1 : 0);
    setField(L, 1, "installed", g_installed ? 1 : 0);
    setField(L, 1, "sites", g_sites);
    setField(L, 1, "projValid", m2lod::projFrom((const float *)PROJECTION).valid ? 1 : 0);
    setField(L, 1, "animated", (double)statTotal(&Stats::animated));
    setField(L, 1, "skippedLod", (double)statTotal(&Stats::skippedLod));
    setField(L, 1, "skippedOffscreen", (double)statTotal(&Stats::skippedOffscreen));
    setField(L, 1, "protected", (double)statTotal(&Stats::prot));
    setField(L, 1, "fresh", (double)statTotal(&Stats::fresh));
    setField(L, 1, "fallback", (double)statTotal(&Stats::fallback));
    setField(L, 1, "bonesCorrected", (double)statTotal(&Stats::bones));
    setField(L, 1, "otherThread", (double)statTotal(&Stats::other));
    setField(L, 1, "fallbackBones", (double)statTotal(&Stats::fbBones));
    setField(L, 1, "fallbackChild", (double)statTotal(&Stats::fbChild));
    setField(L, 1, "fallbackInvert", (double)statTotal(&Stats::fbInvert));
    const double ms = 1000.0 / (double)fstats::g_qpc_freq;
    setField(L, 1, "bonesMs", g_bones.ticks * ms);
    setField(L, 1, "bonesCalls", (double)g_bones.calls);
    setField(L, 1, "skipMs", g_skip.ticks * ms);
    setField(L, 1, "skipCalls", (double)g_skip.calls);
    setField(L, 1, "effectsMs", g_effects.ticks * ms);
    setField(L, 1, "effectsCalls", (double)g_effects.calls);
    setField(L, 1, "lightMs", g_light.ticks * ms);
    setField(L, 1, "lightCalls", (double)g_light.calls);
    setField(L, 1, "advanceMs", g_advance.ticks * ms);
    setField(L, 1, "advanceCalls", (double)g_advance.calls);
    setField(L, 1, "jobStartMs", g_jobStart.ticks * ms);
    setField(L, 1, "jobStartCalls", (double)g_jobStart.calls);
    setField(L, 1, "jobWaitMs", g_jobWait.ticks * ms);
    // m2anim_threads (0.9.66)
    setField(L, 1, "threads", g_pool.workers());
    setField(L, 1, "threadsOn", g_mtOn ? 1 : 0);
    setField(L, 1, "poolFrames", (double)g_mt.frames);
    setField(L, 1, "poolMainRoots", (double)g_mt.mainRoots);
    setField(L, 1, "poolCancelled", (double)g_mt.cancelled);
    setField(L, 1, "poolTooMany", (double)g_mt.tooMany);
    setField(L, 1, "checkFrames", (double)g_mt.checkFrames);
    setField(L, 1, "checkModels", (double)g_mt.checkModels);
    setField(L, 1, "checkBytes", (double)g_mt.checkBytes);
    setField(L, 1, "checkDiffPool", (double)g_mt.diffPar);
    setField(L, 1, "checkDiffSerial", (double)g_mt.diffSerial);
    return 1;
}

bool g_want;
bool g_timers;        // a /dperf wr run wants the timers
bool g_removeRefused; // another DLL stacked on a redirect: never remove again
uint32_t g_frames;

int __fastcall luaTimers(lua_State L) {
    g_timers = lua::argOn(L, 1);
    return 0;
}

// m2anim_threads: the pool follows the wanted worker count (SceneEnd, main thread).
bool g_mtConfigRead;
int g_mtApplied = -1;
inline int clampThreads(int n) { return n < 0 ? 0 : n > m2pool::MAX_WORKERS ? m2pool::MAX_WORKERS : n; }
// Default without m2anim_threads in ducielperf.cfg (0.9.66): 3 workers, at most one per
// logical CPU beside the main thread (2 CPUs: 1, the client's own split; 1 CPU: 0).
int defaultThreads() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    const int n = (int)si.dwNumberOfProcessors - 1;
    return n < 0 ? 0 : n > 3 ? 3 : n;
}
void applyThreads(int n) {
    if (n == g_mtApplied) return;
    g_mtOn = false;
    int got = g_pool.start(n); // stops the old threads first
    const int prio = GetThreadPriority(GetCurrentThread());
    for (int i = 0; i < got; i++) SetThreadPriority(g_pool.worker(i).th, prio);
    g_mtApplied = n;
    g_mtOn = got > 0;
    if (n || got) LOG("m2anim_threads: %d of %d worker threads running (priority %d)%s", got, n, prio,
                      got ? "; the client's M2 job thread is not used" : "");
    else LOG("m2anim_threads: off (the client's M2 job thread)");
}

// DucielPerf_M2AnimThreads([n [, checkEvery]]) -> workers running, wanted, check every
// (live: applied at the next SceneEnd).
int __fastcall luaThreads(lua_State L) {
    if (lua::gettop(L) >= 1 && lua::isnumber(L, 1)) g_mtWant = clampThreads((int)lua::tonumber(L, 1));
    if (lua::gettop(L) >= 2 && lua::isnumber(L, 2)) {
        int k = (int)lua::tonumber(L, 2);
        g_checkEvery = k < 0 ? 0 : k;
        g_checkCount = 0;
    }
    lua::pushnumber(L, g_pool.workers());
    lua::pushnumber(L, g_mtWant);
    lua::pushnumber(L, g_checkEvery);
    return 3;
}

} // namespace

bool m2AnimLodOn() {
    if (g_on || (g_want && !g_failed)) return true;
    // 1.2: ducielperf.cfg is read and the call sites installed at the first frames
    // (m2AnimLodOnSceneEnd); until then, what the file says. The info log's settings line,
    // written at the DLL load, read "m2animlod=0 (saved 1, restart needed)" at every start.
    return !g_configRead && !g_failed && config_int("m2animlod", 1) != 0;
}

bool setM2AnimLod(bool on) {
    if (!on) {
        g_want = false;
        g_on = false; // the redirects stay: the detours call the client's 0x714260 directly
        LOG("m2animlod: off");
        return true;
    }
    if (g_failed) return false;
    config_cache_begin(); // ducielperf.cfg read once for the ~10 keys
    readConfig();
    config_cache_end();
    g_want = true;
    if (g_installed) g_on = true; // else at the next SceneEnd (from the second frame)
    LOG("m2animlod: on");
    return true;
}

void m2AnimLodOnSceneEnd() {
    if (!g_mainTid) g_mainTid = timing::threadId();
    if (timing::threadId() != g_mainTid) return;
    // 1.0: ducielperf.cfg read once for the ~13 keys below (this runs after the startup
    // cache is closed: each config_int opened and parsed the file again, in one frame).
    const bool readCfg = !g_configRead || !g_mtConfigRead;
    if (readCfg) config_cache_begin();
    if (!g_configRead) {
        g_configRead = true;
        if (config_int("m2animlod", 1)) {
            readConfig();
            g_want = true;
        }
    }
    if (!g_mtConfigRead) {
        g_mtConfigRead = true;
        const int cfgThreads = config_int("m2anim_threads", -1);
        g_mtWant = cfgThreads < 0 ? defaultThreads() : clampThreads(cfgThreads);
        g_checkEvery = config_int("m2anim_threads_check", 0);
        if (g_checkEvery < 0) g_checkEvery = 0;
        LOG("m2anim_threads: %d worker threads wanted (0: the client's own job thread), check every %d frames",
            g_mtWant, g_checkEvery);
    }
    if (readCfg) config_cache_end();
    if (g_frames < 2) {
        g_frames++;
        return;
    }
    const bool need = g_want || (g_timers && fstats::g_counting) || g_mtWant > 0;
    if (need && !g_installed && !g_failed) {
        g_sites = 0;
        if (installSites()) {
            g_installed = true;
            LOG("m2animlod: installed (%d of 3 call sites of 0x714260 redirected%s)", g_sites,
                g_want ? "" : ", timers only");
        } else {
            g_failed = true;
            LOG("m2animlod: main-thread call sites not redirected; off");
        }
    } else if (!need && g_installed && !g_removeRefused) {
        g_on = false;
        applyThreads(0);
        if (removeSites()) {
            g_installed = false;
            LOG("m2animlod: call sites back to the client's");
        } else {
            g_removeRefused = true;
        }
    }
    if (g_installed) {
        if (g_want) refreshProtected();
        g_on = g_want;
        setTimeSites(fstats::g_counting); // the timing-only sites, while the frame counters are on
    }
    // Between frames: no batch runs, the workers are idle.
    applyThreads(g_installed && o_anim[0] && o_jobStart && o_jobWait ? g_mtWant : 0);
}

void registerM2AnimLodLua() {
    lua::registerFunction("DucielPerf_GetM2AnimStats", &luaStats);
    lua::registerFunction("DucielPerf_M2AnimTimers", &luaTimers);
    lua::registerFunction("DucielPerf_M2AnimThreads", &luaThreads);
}

} // namespace perf
