// 1.1: merged ground shapes, the group's bookkeeping, host-testable (models.cpp keeps one
// for its model slots; tests/test_shapemerge.cpp drives the same on fake models): which
// merged shapes must be cut again, and against what, when a shape of their group comes,
// goes, moves, turns or changes. The cut itself: shapemerge_core.h.
//
// At rest, every merged shape's cut is the one its group as drawn now gives, whatever the
// order and timing of what came before (11 Dec 2026: rings left uncut after a /reload):
//   - a shape tells its group (marks the shapes its change can reach) when it comes, goes,
//     is fitted, and when it settles (still for SETTLE_MS) after moving: a move under the
//     fit's `move` yards, or two moves before a fit, are told too (they were not: their
//     neighbours kept a cut around where they had been, for good);
//   - a settled shape whose own cut was made elsewhere is cut again;
//   - all that the others test of it is told: its point (and height, with zCut), reach,
//     shown facing (not a plain circle's), line of sight outline, kind and sizes (a new
//     zCut, hole or angle that keeps the reach counts too);
//   - a mark only goes to the shapes whose triangles the change can reach, against the
//     marked shape's mesh as drawn now (its edges always, its fill only when the mover comes
//     first: lower id, only those hide a fill; 1.1: or when its fill fades from the group's
//     outline, spec.fadeIn, and it has no edge: its band changes when a shape crosses its
//     outline, which with an edge cuts that). What changed: the mover's area where it was
//     and where it is (a disc of its reach); for a plain circle that only moved (same size,
//     same zCut height) by d, only the band within d inside its edge, where it was and
//     where it is (what is deeper inside was inside before and after; 1.1: and fadeIn deeper
//     for a shape whose fill fades from the group's outline). So a ring moving in
//     the empty middle of a ring without fill, or a big ring moving a little around small
//     ones well inside it, marks nothing. Nor is a shape all inside a plain circle of its
//     group that comes first (no hole, line of sight or zCut: all its triangles are hidden
//     whatever the mover does) marked by another shape; that circle's own moves still mark it.
#pragma once

#include <math.h>
#include <stdint.h>

#include <utility>
#include <vector>

#include "shapemerge_core.h"

namespace shapemerge {

constexpr float TOLD_MOVE = 0.05f;  // yards: a move under this is not told
constexpr float TOLD_TURN = 0.01f;  // radians
constexpr float STILL_MOVE = 0.01f; // yards in a frame: not moving
constexpr float STILL_TURN = 0.002f;
constexpr uint32_t SETTLE_MS = 150; // still this long after moving: settled

// A merged shape as its group sees it now (the owner fills it from its model).
struct Seen {
    int id = 0;         // 0: none
    uint32_t group = 0; // spec.merge
    int addon = 0, map = 0;
    float x = 0, y = 0, z = 0; // its ground point, as drawn now
    float turn = 0;            // its shown facing
    const ringmodel::ShapeSpec *spec = nullptr;
    bool fitted = false; // drawn from a fit (else flat: no mesh yet)
};

// What the others test of a spec (shapemerge::other) besides its reach and outline.
inline uint32_t shapeHash(const ringmodel::ShapeSpec &s) {
    const float f[6] = {(float)s.kind, s.a, s.b, s.c, s.rot, s.zCut};
    uint32_t h = 2166136261u;
    const uint8_t *p = (const uint8_t *)f;
    for (size_t i = 0; i < sizeof f; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

// Turning changes nothing of it.
inline bool turnless(const ringmodel::ShapeSpec &s) { return s.kind == ringmodel::CIRCLE && !s.los; }

// Squared distance from the origin to segment ab.
inline float segDist2(float ax, float ay, float bx, float by) {
    const float dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy;
    float t = l > 0 ? -(ax * dx + ay * dy) / l : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    const float x = ax + t * dx, y = ay + t * dy;
    return x * x + y * y;
}

// A mesh's empty middle (vertices around its point): no edge triangle nearer its point than
// *edge, no fill triangle nearer than *fill (1e30: none).
inline void meshHoles(const ringmodel::Mesh &m, float *edge, float *fill) {
    float e = 1e30f, f = 1e30f;
    for (size_t t = 0; t + 2 < m.t.size(); t += 3) {
        const ringmodel::MV &a = m.v[m.t[t]], &b = m.v[m.t[t + 1]], &c = m.v[m.t[t + 2]];
        const float c1 = a.x * b.y - a.y * b.x, c2 = b.x * c.y - b.y * c.x, c3 = c.x * a.y - c.y * a.x;
        float d = 0; // the point inside the triangle (or one of no area): 0
        if (!((c1 >= 0 && c2 >= 0 && c3 >= 0) || (c1 <= 0 && c2 <= 0 && c3 <= 0)))
            d = fminf(segDist2(a.x, a.y, b.x, b.y), fminf(segDist2(b.x, b.y, c.x, c.y), segDist2(c.x, c.y, a.x, a.y)));
        if (t < m.fillEnd) f = fminf(f, d);
        else e = fminf(e, d);
    }
    *edge = e < 1e30f ? sqrtf(e) : 1e30f;
    *fill = f < 1e30f ? sqrtf(f) : 1e30f;
}

struct Group {
    struct Slot {
        ringmodel::Mesh mesh;       // the fit in use before the cut (draped, zCut applied)
        ringmodel::Outline outline; // its line of sight radii (shape space) when spec.los
        uint64_t base = 0;          // the fit's key before the cut (heights, outline)
        float holeEdge = 0, holeFill = 0; // meshHoles of mesh, when holes (found when first needed)
        bool holes = false;
        bool in = false;                  // in the list
        bool dirty = false;               // a change in its group can reach it: cut again
        uint64_t markedAt = 0;            // when it was marked (marks then): the oldest is cut first
        uint32_t retryAt = 0;             // a cut alone failed (no file room, entity refused): not before
        // What the group last heard of it; wander: farthest it went from (tx, ty) since.
        bool told = false;
        float tx = 0, ty = 0, tz = 0, treach = 0, tturn = 0, wander = 0;
        uint64_t toutline = 0;
        uint32_t tshape = 0;
        // Its motion: last frame's point and facing, when it last moved.
        float lx = 0, ly = 0, lz = 0, lturn = 0;
        uint32_t movedAt = 0;
        bool moving = false;
        // Where its own cut was made (as drawn then).
        bool cut = false;
        float cx = 0, cy = 0, cz = 0, cturn = 0;
    };
    std::vector<Slot> s;
    std::vector<int> list; // the slots of the merged shapes
    Seen (*seen)(int slot);
    uint64_t marks = 0;   // shapes marked to be cut again
    uint64_t settles = 0; // tells of a shape that settled

    Group(int n, Seen (*fn)(int)) : s((size_t)n), seen(fn) {}

    void mark(Slot &st) { st.dirty = true, st.markedAt = ++marks; }

    // The next shape to cut alone: the one marked first of the merged shapes on this map
    // waiting for a cut, past a failed one's retry time; -1: none. Only the marks order them,
    // not the fits' order, drape time or ray budget, so a waiting shape is always cut in turn
    // (the bug of 11 Dec, mergeVersion 2: 22 marked rings never cut behind the fits).
    int nextCut(uint32_t now, int map) const {
        int best = -1;
        for (int i : list) {
            const Slot &st = s[i];
            if (!st.dirty || (st.retryAt && (int32_t)(now - st.retryAt) < 0)) continue;
            const Seen me = seen(i);
            if (!me.id || me.map != map) continue;
            if (best < 0 || st.markedAt < s[best].markedAt) best = i;
        }
        return best;
    }
    // i's cut alone failed: it waits, tried again from `until`.
    void cutFailed(int i, uint32_t until) {
        Slot &st = s[i];
        if (!st.dirty) mark(st);
        st.retryAt = until ? until : 1;
    }

    int waiting() const {
        int n = 0;
        for (int i : list) n += s[i].dirty;
        return n;
    }

    // The shapes of i's group whose areas may meet i's drawn at (x, y): as they are drawn now.
    void others(int i, float x, float y, std::vector<Other> &out) const {
        out.clear();
        const Seen a = seen(i);
        const float ra = reach(*a.spec);
        for (int j : list) {
            if (j == i) continue;
            const Seen b = seen(j);
            if (!b.id || !merges(a.group, a.addon, b.group, b.addon) || b.map != a.map) continue;
            if (!meets(x, y, ra, b.x, b.y, reach(*b.spec))) continue;
            const ringmodel::Outline *o = b.fitted && b.spec->los ? &s[j].outline : nullptr;
            out.push_back(other(*b.spec, b.x, b.y, b.z, b.turn, o, b.id < a.id));
        }
    }

    // What i hides may have changed in the disc (x, y, r) less the disc (x, y, in) (in <= 0:
    // none): the shapes of its group whose triangles, as drawn now, that reaches are cut again.
    // Not one all inside a plain circle of its group that comes first (other than i): all its
    // triangles hidden whatever i does.
    struct Near {
        int j;
        Seen o;
    };
    struct Cover {
        float x, y, r;
        int id, map;
    };
    std::vector<Near> nearBuf;
    std::vector<Cover> coverBuf;
    void markNear(int i, float x, float y, float r, float in = 0) {
        const Seen me = seen(i);
        nearBuf.clear(), coverBuf.clear();
        for (int j : list) {
            if (j == i) continue;
            const Seen o = seen(j);
            if (!o.id || !merges(me.group, me.addon, o.group, o.addon)) continue;
            nearBuf.push_back({j, o});
            const ringmodel::ShapeSpec &c = *o.spec;
            if (c.kind == ringmodel::CIRCLE && !c.los && c.b <= 0 && c.zCut <= 0) // hides all its disc
                coverBuf.push_back({o.x, o.y, reach(c), o.id, o.map});
        }
        for (const Near &n : nearBuf) {
            const Seen &o = n.o;
            const float ro = reach(*o.spec), d = hypotf(o.x - x, o.y - y);
            // 1.1 fadeIn: its fill's alpha reads i's depth (shapemerge::fadeFill), whatever comes
            // first, but only up to its fadeIn: the unchanged middle is that much smaller. And
            // only where i reaches out of it (inside it, its own depth is the larger): then i
            // crosses its outline, so its edge band when it has one, else its fill's hole.
            const bool fades = ringmodel::hasFadeIn(*o.spec);
            const float inO = fades ? in - o.spec->fadeIn : in;
            if (d >= ro + r) continue;                          // apart
            if (inO > 0 && d + ro + TOLD_MOVE <= inO) continue; // all of it in the unchanged middle
            Slot &so = s[n.j];
            if (so.dirty) continue;
            if (!so.mesh.v.empty() && d + r + TOLD_MOVE <= ro) { // its fit known, the disc within its
                                                                 // reach: not when in its empty middle
                if (!so.holes) meshHoles(so.mesh, &so.holeEdge, &so.holeFill), so.holes = true;
                const float hole = me.id < o.id || (fades && so.holeEdge >= 1e30f) ? fminf(so.holeEdge, so.holeFill)
                                                                                    : so.holeEdge;
                if (d + r + TOLD_MOVE <= hole) continue;
            }
            bool covered = false;
            for (const Cover &c : coverBuf)
                covered |= c.id < o.id && c.map == o.map && hypotf(c.x - o.x, c.y - o.y) + ro + TOLD_MOVE <= c.r;
            if (covered) continue;
            mark(so);
        }
    }

    bool knows(const Slot &st, const Seen &me, float r, uint64_t oh, uint32_t sh) const {
        return st.told && fabsf(me.x - st.tx) < TOLD_MOVE && fabsf(me.y - st.ty) < TOLD_MOVE &&
               (me.spec->zCut <= 0 || fabsf(me.z - st.tz) < TOLD_MOVE) && r == st.treach && oh == st.toutline &&
               sh == st.tshape && (turnless(*me.spec) || fabsf(remainderf(me.turn - st.tturn, TAU)) < TOLD_TURN);
    }

    // The group hears of i as it is now: the shapes its old and new areas can reach are cut
    // again. Nothing when the group knows it so already, unless `force` (it went away and
    // came back). True when told.
    bool tell(int i, bool force = false) {
        Slot &st = s[i];
        const Seen me = seen(i);
        const float r = reach(*me.spec);
        const uint64_t oh = me.fitted && me.spec->los ? st.outline.hash() : 0;
        const uint32_t sh = shapeHash(*me.spec);
        if (!force && knows(st, me, r, oh, sh)) return false;
        // A plain circle that only moved (from anywhere within `wander` of where it told):
        // only the band within d of its edge changed, where it was and where it is.
        const bool moved = st.told && turnless(*me.spec) && me.spec->b <= 0 && r == st.treach && sh == st.tshape &&
                           oh == st.toutline && (me.spec->zCut <= 0 || fabsf(me.z - st.tz) < TOLD_MOVE);
        if (moved) {
            const float d = hypotf(me.x - st.tx, me.y - st.ty) + st.wander;
            markNear(i, st.tx, st.ty, r + st.wander, r - d - st.wander);
            markNear(i, me.x, me.y, r, r - d);
        } else {
            if (st.told) markNear(i, st.tx, st.ty, st.treach + st.wander);
            markNear(i, me.x, me.y, r);
        }
        st.told = true, st.tx = me.x, st.ty = me.y, st.tz = me.z, st.treach = r, st.tturn = me.turn;
        st.toutline = oh, st.tshape = sh, st.wander = 0;
        return true;
    }

    // i joins its spec's group (a spawn, or a new spec with a group).
    void join(int i) {
        if (s[i].in) leave(i);
        s[i] = Slot{};
        Slot &st = s[i];
        st.in = true;
        list.push_back(i);
        const Seen me = seen(i);
        st.lx = me.x, st.ly = me.y, st.lz = me.z, st.lturn = me.turn;
        tell(i);
    }

    // i leaves its group (removed, or a new spec without it or with another group): before
    // its model changes.
    void leave(int i) {
        Slot &st = s[i];
        if (!st.in) return;
        if (st.told) markNear(i, st.tx, st.ty, st.treach + st.wander);
        const Seen me = seen(i);
        markNear(i, me.x, me.y, reach(*me.spec));
        for (size_t k = 0; k < list.size(); k++)
            if (list[k] == i) {
                list.erase(list.begin() + (ptrdiff_t)k);
                break;
            }
        st = Slot{};
    }

    // i was cut as it is drawn now (a fit's cut, or a cut alone that made or found its file).
    void cutMade(int i) {
        Slot &st = s[i];
        const Seen me = seen(i);
        st.dirty = false, st.cut = true, st.retryAt = 0;
        st.cx = me.x, st.cy = me.y, st.cz = me.z, st.cturn = me.turn;
    }

    // i's fit was made and is drawn: mesh (before the cut), outline and base when it is a new
    // one (null: the file in use lays the same), mesh taken (swapped with the slot's buffers,
    // no copy). Its cut is fresh; the group hears of it.
    void fitted(int i, ringmodel::Mesh *mesh, const ringmodel::Outline *outline, uint64_t base) {
        Slot &st = s[i];
        if (mesh) {
            std::swap(st.mesh, *mesh);
            st.outline = *outline;
            st.base = base;
            st.holes = false;
        }
        cutMade(i);
        tell(i);
    }

    // Once a frame, after the shapes moved: a shape that settles (still for SETTLE_MS) after
    // moving tells its group where it is, and is cut again when its own cut was made elsewhere.
    void frame(uint32_t now, int map) {
        for (size_t k = 0; k < list.size(); k++) {
            const int i = list[k];
            Slot &st = s[i];
            const Seen me = seen(i);
            if (!me.id || me.map != map) continue;
            const bool rnd = turnless(*me.spec);
            const bool moved = fabsf(me.x - st.lx) >= STILL_MOVE || fabsf(me.y - st.ly) >= STILL_MOVE ||
                               fabsf(me.z - st.lz) >= TOLD_MOVE ||
                               (!rnd && fabsf(remainderf(me.turn - st.lturn, TAU)) >= STILL_TURN);
            st.lx = me.x, st.ly = me.y, st.lz = me.z, st.lturn = me.turn;
            if (moved) {
                st.moving = true, st.movedAt = now;
                if (st.told) st.wander = fmaxf(st.wander, hypotf(me.x - st.tx, me.y - st.ty));
                continue;
            }
            if (!st.moving || (int32_t)(now - st.movedAt) < (int32_t)SETTLE_MS) continue;
            st.moving = false;
            if (tell(i, st.wander >= TOLD_MOVE)) settles++;
            const bool cutHere = fabsf(me.x - st.cx) < TOLD_MOVE && fabsf(me.y - st.cy) < TOLD_MOVE &&
                                 fabsf(me.z - st.cz) < TOLD_MOVE &&
                                 (rnd || fabsf(remainderf(me.turn - st.cturn, TAU)) < TOLD_TURN);
            if (st.cut && !cutHere && !st.dirty) mark(st);
        }
    }
};

} // namespace shapemerge
