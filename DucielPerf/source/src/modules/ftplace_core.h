// ft_projcache (0.9.13): a faster, exact copy of the client's screen-rect
// placer used by every floating combat number (docs/floating-combat-text-analysis.md,
// "0.9.13: the placer").
//
// The client (0x5097A0, reached from each number's update through 0x509520 ->
// 0x509720) moves a number's screen rect so that it does not overlap the
// rects already placed this frame (layer 1 at 0xBE0B9C: chat bubbles, then
// the numbers drawn before it). It runs a breadth-first search (FIFO list of
// BFSNODE at 0xBE0BF8, nodes recycled through 0xBE0C38): each popped rect is
// tested against the whole layer; if it overlaps rect s, its 4 children are
// the rect pushed past s upwards / left / right / down, in an order picked
// from the rect's screen-edge flags (table 0x8087E0, 9 rows of 4). The first
// popped rect that overlaps nothing is the answer; after maxIter pops
// ((W/width+1) x (H/height+1), 0x509DD0) or an empty queue it gives up and
// returns the rect unchanged. There is no visited set, so the same rect is
// queued and rescanned over and over: each pop costs 4 full layer scans.
//
// placeFast() returns the same rect, bit for bit: every pop is still counted
// against maxIter (the queue keeps every entry, duplicates included), but each
// distinct rect is tested against the layer once (memo), and one scan serves
// all 4 directions (the first overlapping rect does not depend on the
// direction). placeReference() (FTPLACE_REFERENCE, tests) is a literal port of the
// client's loop; in game, ft_projcache 2 runs the client's own code next to it.
//
// Rects are {top, left, bottom, right} in the client's screen units (y up).
// Arithmetic: every client operation here is one float add/sub stored to a
// float, which gives the same result in SSE and in x87 at any precision.
#pragma once

#include <stdint.h>
#include <string.h>

namespace ftplace {

struct Rect {
    float t, l, b, r; // [0] top, [1] left, [2] bottom, [3] right
};

inline bool equal(const Rect &a, const Rect &b) { // the client's fcomp tests: +0 == -0, NaN never equal
    return a.t == b.t && a.l == b.l && a.b == b.b && a.r == b.r;
}
inline bool sameBits(const Rect &a, const Rect &b) { return memcmp(&a, &b, sizeof a) == 0; }

// 0x509220: index of the first layer rect that q overlaps, -1 if none.
// Unordered compares (NaN) count as overlapping, as in the client.
inline int firstOverlap(const Rect *layer, uint32_t n, const Rect &q) {
    for (uint32_t i = 0; i < n; i++) {
        const Rect &s = layer[i];
        if (q.r <= s.l || q.l >= s.r || q.t <= s.b || q.b >= s.t) continue;
        return (int)i;
    }
    return -1;
}

// 0x5091C0 / 0x509300 / 0x509360 / 0x5093C0 (fn table 0x808870): q pushed
// past s in direction d (0 up, 1 left, 2 right, 3 down).
inline Rect shift(const Rect &q, const Rect &s, int d) {
    Rect o = q;
    float k;
    switch (d) {
    case 0: k = s.t - q.b; o.t = q.t + k; o.b = q.b + k; break;
    case 1: k = q.r - s.l; o.l = q.l - k; o.r = q.r - k; break;
    case 2: k = s.r - q.l; o.l = q.l + k; o.r = q.r + k; break;
    case 3: k = q.t - s.b; o.t = q.t - k; o.b = q.b - k; break;
    }
    return o;
}

// What a search needs from the client. offscreen(): 0x509BF0(null, 1, rect),
// non-zero when the rect crosses a screen edge (such rects get no children).
struct Env {
    const Rect *layer;
    uint32_t count;
    const int32_t *order; // the 4 directions of this search: row `start` of 0x8087E0 (-1 = none)
    uint32_t (*offscreen)(const Rect &, void *ctx);
    void *ctx;
};

enum Status { FOUND, GAVE_UP, TOO_BIG };

// Same result, faster. TOO_BIG: the search needs more memory than it has
// (callers then run the client's own code).
constexpr uint32_t MAX_RECTS = 8192;         // distinct rects in one search
constexpr uint32_t MAX_QUEUE = 65536;        // queue entries in one search
constexpr uint32_t MAX_ITER = MAX_QUEUE / 4; // larger maxIter: not handled

struct Work {
    struct Node {
        Rect rect;
        uint8_t state; // 0 not expanded, 1 no children, 2 overlaps nothing (answer), 3 children
        Rect found;
        int32_t child[4];
        uint32_t slot; // its entry in hash
    };
    Node nodes[MAX_RECTS];
    uint32_t count;
    int32_t hash[MAX_RECTS * 2]; // node index + 1, 0 = empty (open addressing)
    int32_t queue[MAX_QUEUE];
    // Statistics of the last search.
    uint32_t pops, scans;
};

inline uint32_t hashRect(const Rect &r) {
    uint32_t w[4];
    memcpy(w, &r, sizeof w);
    uint32_t h = 2166136261u;
    for (int i = 0; i < 4; i++) h = (h ^ w[i]) * 16777619u;
    return h ^ (h >> 15);
}

// Index of r in w.nodes (added if new), -1 when full.
inline int32_t intern(Work &w, const Rect &r) {
    const uint32_t mask = MAX_RECTS * 2 - 1;
    for (uint32_t h = hashRect(r) & mask;; h = (h + 1) & mask) {
        int32_t k = w.hash[h];
        if (!k) {
            if (w.count >= MAX_RECTS) return -1;
            Work::Node &n = w.nodes[w.count];
            n.rect = r;
            n.state = 0;
            n.slot = h;
            w.hash[h] = (int32_t)++w.count;
            return (int32_t)w.count - 1;
        }
        if (sameBits(w.nodes[k - 1].rect, r)) return k - 1;
    }
}

inline Status placeFast(Work &w, const Env &e, const Rect &orig, const Rect &root, uint32_t max_iter,
                        Rect &result) {
    if (max_iter > MAX_ITER) return TOO_BIG;
    // Only the slots used by the last search are cleared.
    for (uint32_t i = 0; i < w.count; i++) w.hash[w.nodes[i].slot] = 0;
    w.count = 0;
    w.pops = w.scans = 0;
    int32_t id = intern(w, root);
    uint32_t qh = 0, qt = 0;
    w.queue[qt++] = id;
    for (uint32_t i = 0;; i++) {
        if (i >= max_iter || qh == qt) {
            result = orig;
            return GAVE_UP;
        }
        Work::Node *n = &w.nodes[w.queue[qh++]];
        w.pops++;
        if (n->state == 0) {
            if (e.offscreen(n->rect, e.ctx)) {
                n->state = 1;
            } else {
                int s = firstOverlap(e.layer, e.count, n->rect);
                w.scans++;
                n->state = 1;
                for (int k = 0; k < 4; k++) {
                    n->child[k] = -1;
                    int d = e.order[k];
                    if (d < 0) continue;
                    Rect c = s < 0 ? n->rect : shift(n->rect, e.layer[s], d);
                    if (equal(c, n->rect)) {
                        n->state = 2;
                        n->found = c;
                        break;
                    }
                    int32_t ci = intern(w, c); // nodes never move: n stays valid
                    if (ci < 0) return TOO_BIG;
                    n->child[k] = ci;
                    n->state = 3;
                }
                if (n->state == 2) {
                    for (int k = 0; k < 4; k++) n->child[k] = -1;
                }
            }
        }
        if (n->state == 2) {
            result = n->found;
            return FOUND;
        }
        if (n->state == 3) {
            for (int k = 0; k < 4; k++) {
                if (n->child[k] < 0) continue;
                if (qt >= MAX_QUEUE) return TOO_BIG;
                w.queue[qt++] = n->child[k];
            }
        }
    }
}

#ifdef FTPLACE_REFERENCE
// The client's loop, literally (4 scans per pop; tests only). root = the
// clamped rect. FOUND: result = the free rect; GAVE_UP: result = orig.
inline Status placeReference(const Env &e, const Rect &orig, const Rect &root, uint32_t max_iter, Rect &result) {
    static Rect q[1 << 20];
    uint32_t qh = 0, qt = 0;
    q[qt++] = root;
    for (uint32_t i = 0;; i++) {
        if (i >= max_iter || qh == qt) {
            result = orig;
            return GAVE_UP;
        }
        Rect node = q[qh++];
        for (int k = 0; k < 4; k++) {
            if (e.offscreen(node, e.ctx)) continue;
            int d = e.order[k];
            if (d < 0) continue;
            int s = firstOverlap(e.layer, e.count, node); // every direction scans again, as in the client
            Rect c = s < 0 ? node : shift(node, e.layer[s], d);
            if (equal(c, node)) {
                result = c;
                return FOUND;
            }
            if (qt >= (1u << 20)) return TOO_BIG;
            q[qt++] = c;
        }
    }
}
#endif

// 0x509720 after the search: the number's anchor point and the "moved" flag.
inline void placeOutput(const Rect &res, const Rect &orig, float out[2], uint32_t *moved) {
    *moved = equal(res, orig) ? 0 : 1;
    float x = res.r + res.l;
    out[0] = x * 0.5f;
    out[1] = res.t;
}

} // namespace ftplace
