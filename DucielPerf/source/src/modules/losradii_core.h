// Ground shapes cut by the line of sight (1.1; no game dependencies: tests/test_losradii.cpp).
//
// For a circle or cone spec with `los`, the radius in each direction stops where a mob
// standing at the shape's point stops seeing a player standing there: the segment from
// the eyes E = (x, y, z + eye) to the target T(d) = (x + d cos t, y + d sin t,
// ground(T) + to) is tested with CWorld::Intersect, as the server tests its aggro line
// of sight (Object.cpp IsWithinLOSAtPosition: head to head, vmaps without the terrain).
//
//   directions t_j = 2 pi j / K in world axes (whatever the shape's facing: a cone takes
//   those of its sector and one more on each side);
//   per direction: a ray E -> T(R). Nothing hit: r = R. Hit at fraction f: r0 = f R (the
//   segment is straight, so f is also the share of the horizontal distance), then a ray
//   E -> T(r0 - 0.5): seen, r = r0; else (the long ray cut a floor or steps the short
//   one does not) a search on [0, r0 - 0.5], 4 halvings, r = the farthest seen;
//   then one level of subdivision: where two neighbours differ by more than
//   max(2, 0.15 R), a ray at the middle angle (K / 2 at most).
//
// Radii are kept in a Cache (LRU, 256 entries) keyed on the map, the point (0.5 yard,
// z 0.25), eye and target heights (0.1), R, K and the flags: a mob standing still never
// casts again, and the player moving changes nothing. A computation the frame's ray
// budget cuts short (a ray refused) keeps what it found and goes on at the next call.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "ringmodel.h"

namespace losradii {

constexpr float TAU = 6.28318530718f;
constexpr float UNKNOWN = -1.0f; // not cast yet
constexpr float NONE = -2.0f;    // middle direction: no ray needed (neighbours close enough)
constexpr float CONFIRM_BACK = 0.5f;
constexpr int HALVINGS = 4;
constexpr float DEFAULT_HEIGHT = 2.0f;  // the server's collision height when a model has none
constexpr float MAX_SEGMENT = 150.0f;   // UnitXP_SP3 saw a crash with a longer CWorld::Intersect ray

enum RayResult { CLEAR, HIT, REFUSED };

struct Params {
    float R;     // radius, yards
    int K;       // directions per full turn
    float eye;   // eye height above the point
    float to;    // target height above the ground
};

// Radii by direction (yards), UNKNOWN until cast. mid[j]: at angle t_j + pi / K.
struct Radii {
    int K = 0;
    std::vector<float> r, mid;
    void reset(int k) {
        K = k;
        r.assign(k, UNKNOWN);
        mid.assign(k, UNKNOWN);
    }
};

inline float dirAngle(int j, int K) { return TAU * (float)j / (float)K; }

// Directions a shape needs: all for a full circle; for a cone of `span` radians centred
// on world angle `centre`, those within it and one more on each side (so its sides are
// interpolated between two known directions).
inline std::vector<uint8_t> neededDirs(int K, float centre, float span) {
    std::vector<uint8_t> need(K, 0);
    const float step = TAU / (float)K;
    for (int j = 0; j < K; j++) {
        float d = fabsf(remainderf(dirAngle(j, K) - centre, TAU));
        need[j] = span >= TAU - 1e-4f || d <= span / 2 + step + 1e-4f;
    }
    return need;
}

struct Counts {
    int rays = 0;       // rays cast (refused ones not counted)
    int dirs = 0;       // directions and middles computed now
    int cachedDirs = 0; // directions needed and already known
    int cut = 0;        // needed directions shorter than R
    int mids = 0;       // middle rays cast now
};

// A ray from s to e: ray(s, e, &fraction) -> CLEAR, HIT (fraction of the segment where),
// REFUSED (the frame's budget is spent). ground(x, y, &z) -> false when refused, else
// true with the ground's height under (x, y) (the caller falls back to something itself).
// False: cut short by a refusal (what was found is kept in rd; call again later).
template <typename Ray, typename Ground>
bool compute(Radii &rd, const Params &p, float ox, float oy, float oz, const std::vector<uint8_t> &need, Ray &&ray,
             Ground &&ground, Counts *c = nullptr) {
    Counts dummy;
    if (!c) c = &dummy;
    if (rd.K != p.K || (int)rd.r.size() != p.K || (int)rd.mid.size() != p.K) rd.reset(p.K);
    const float E[3] = {ox, oy, oz + p.eye};
    // Distance seen along world angle t; false when refused.
    auto seen = [&](float t, float *out) -> bool {
        const float ct = cosf(t), st = sinf(t);
        auto cast = [&](float d, float *frac) -> RayResult {
            float T[3] = {ox + d * ct, oy + d * st, oz};
            if (!ground(T[0], T[1], &T[2])) return REFUSED;
            T[2] += p.to;
            float f = 1.0f;
            RayResult r = ray(E, T, &f);
            if (r != REFUSED) c->rays++;
            *frac = f;
            return r;
        };
        float f = 1.0f;
        RayResult r = cast(p.R, &f);
        if (r == REFUSED) return false;
        if (r == CLEAR) return *out = p.R, true;
        const float r0 = (f > 0 ? f < 1 ? f : 1.0f : 0.0f) * p.R;
        if (r0 - CONFIRM_BACK <= 0.05f) return *out = r0, true;
        r = cast(r0 - CONFIRM_BACK, &f);
        if (r == REFUSED) return false;
        if (r == CLEAR) return *out = r0, true;
        float lo = 0, hi = r0 - CONFIRM_BACK;
        for (int i = 0; i < HALVINGS; i++) {
            float m = (lo + hi) / 2;
            r = cast(m, &f);
            if (r == REFUSED) return false;
            if (r == CLEAR) lo = m;
            else hi = m;
        }
        return *out = lo, true;
    };
    for (int j = 0; j < p.K; j++) {
        if (!need[j]) continue;
        if (rd.r[j] < 0) {
            float r;
            if (!seen(dirAngle(j, p.K), &r)) return false;
            rd.r[j] = r, c->dirs++;
        } else {
            c->cachedDirs++;
        }
        if (rd.r[j] < p.R - 1e-3f) c->cut++;
    }
    // One level of subdivision where neighbours differ much (a shadow's edge).
    const float jump = fmaxf(2.0f, 0.15f * p.R);
    int mids = 0;
    for (int j = 0; j < p.K; j++) mids += rd.mid[j] >= 0;
    for (int j = 0; j < p.K; j++) {
        int k = (j + 1) % p.K;
        if (!need[j] || !need[k] || rd.mid[j] != UNKNOWN) continue;
        if (fabsf(rd.r[j] - rd.r[k]) <= jump || mids >= p.K / 2) {
            rd.mid[j] = NONE;
            continue;
        }
        float r;
        if (!seen(dirAngle(j, p.K) + TAU / (float)(2 * p.K), &r)) return false;
        rd.mid[j] = r, mids++, c->mids++, c->dirs++;
    }
    return true;
}

// The known radii as an outline in shape space: shape angle = world angle - turn (the
// shape's facing plus its rotation). Only the needed directions (a cone's sector). R: the
// uncut radius.
inline ringmodel::Outline outline(const Radii &rd, const std::vector<uint8_t> &need, float turn, float R) {
    std::vector<std::pair<float, float>> s;
    for (int j = 0; j < rd.K; j++) {
        if (!need[j]) continue;
        if (rd.r[j] >= 0) s.push_back({dirAngle(j, rd.K) - turn, rd.r[j]});
        if (rd.mid[j] >= 0) s.push_back({dirAngle(j, rd.K) + TAU / (float)(2 * rd.K) - turn, rd.mid[j]});
    }
    for (auto &x : s) {
        x.first -= floorf(x.first / TAU) * TAU;
        if (x.first >= TAU) x.first = 0;
    }
    std::sort(s.begin(), s.end());
    ringmodel::Outline o;
    o.full = R;
    for (auto &x : s)
        if (o.a.empty() || x.first - o.a.back() > 1e-6f) o.a.push_back(x.first), o.r.push_back(x.second);
    return o;
}

// --- Cache -----------------------------------------------------------------------------------

struct Key {
    uint32_t map;
    int32_t x, y, z;   // 0.5, 0.5, 0.25 yard
    int16_t eye, to;   // 0.1 yard
    int16_t R;         // 0.1 yard
    uint16_t K;
    uint32_t flags;
};

inline Key makeKey(uint32_t map, float x, float y, float z, float eye, float to, float R, int K, uint32_t flags) {
    Key k;
    memset(&k, 0, sizeof k);
    k.map = map;
    k.x = (int32_t)floorf(x * 2.0f + 0.5f);
    k.y = (int32_t)floorf(y * 2.0f + 0.5f);
    k.z = (int32_t)floorf(z * 4.0f + 0.5f);
    k.eye = (int16_t)floorf(eye * 10.0f + 0.5f);
    k.to = (int16_t)floorf(to * 10.0f + 0.5f);
    k.R = (int16_t)floorf(R * 10.0f + 0.5f);
    k.K = (uint16_t)K;
    k.flags = flags;
    return k;
}

struct Stats {
    uint64_t fits = 0;       // LoS shapes whose radii were all found (one per fit)
    uint64_t rays = 0;       // rays cast for them (DP_LineOfSight's not counted)
    uint64_t cacheHits = 0;  // fits whose radii were all known already: no ray
    uint64_t pending = 0;    // computations cut short by the frame's ray budget
    uint64_t evicted = 0;
    double ms = 0;           // time spent on the radii (rays and ground)
};

struct Cache {
    struct Entry {
        Key key;
        Radii radii;
        uint32_t used;
    };
    std::vector<Entry> e;
    size_t cap = 256;
    uint32_t clock = 0;
    uint32_t map = 0xFFFFFFFFu;
    Stats stats;

    void clear() { e.clear(); }
    void setMap(uint32_t m) {
        if (m != map) clear(), map = m;
    }
    // The entry for this key (a new one with nothing known, over the least recently used
    // when full). The reference is valid until the next get.
    Radii &get(const Key &k, bool *found = nullptr) {
        for (Entry &x : e)
            if (memcmp(&x.key, &k, sizeof k) == 0) {
                x.used = ++clock;
                if (found) *found = true;
                return x.radii;
            }
        if (found) *found = false;
        Entry *slot;
        if (e.size() < cap) {
            e.emplace_back();
            slot = &e.back();
        } else {
            slot = &e[0];
            for (Entry &x : e)
                if (x.used < slot->used) slot = &x;
            stats.evicted++;
        }
        slot->key = k;
        slot->radii = Radii{};
        slot->used = ++clock;
        return slot->radii;
    }
};

} // namespace losradii
