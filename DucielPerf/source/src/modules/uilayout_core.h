// Layout queue: the client's CLayoutFrame "queue for layout" (0x7681B0) and a
// faster search that gives the same list order.
//
// Pending frames form one global intrusive list (TSList): link offset in
// [0xCF0BEC], sentinel link at 0xCF0BF0 = {prev link, first element}. A
// link is {prev link*, next element*}; the last element's `next` is the
// sentinel link's address with bit 0 set. A frame is in the list iff its
// link's `next` is non-zero.
//
// 0x7681B0 (this = CLayoutFrame*), when the frame is not in the list yet:
// walks the list from the head and stops at the first pending frame F that
// has one of its 9 anchor points relative to `this` (point->vtbl[3](),
// CFramePoint::GetRelativeTo, 0x767D70: returns point+0xC). `this` is
// inserted before F (laid out first), or at the tail when there is none;
// then its retry counter (+0x38) is set to 6. The walk costs the whole list
// in the usual case (no pending frame is anchored to `this`).
//
// Every CLayoutFrame also keeps the frames anchored to it in a dependents
// list (+0x34; entry {prev, next, CLayoutFrame*, point mask}, kept by
// SetPoint 0x767C70 / SetAllPoints 0x767DB0 through AddDependent 0x767EE0
// and by ClearPoint / ClearAllPoints through RemoveDependent 0x767FA0;
// ClassicAPI's ClearPoint also calls 0x767FA0). The fast search walks that
// list instead: the pending frames anchored to `this` (checked with the same
// GetRelativeTo test, so a stale entry is ignored). None: tail; one: before
// it; several: the first of them in list order (a walk from the head that
// stops there, no anchor calls). More than MAX_CAND: not decided, the
// caller runs the client's code.
//
// Used by ducielperf.dll (perf part `layoutqueue`, perf_layoutqueue.cpp) and
// formerly by the standalone uilayoutfix.dll (removed in 1.0). Pure logic
// on 32-bit addresses so the host test (tests/test_uilayout.cpp) runs the
// same code on fake frames.
#pragma once

#include <stdint.h>

namespace uilayout {

// CLayoutFrame
constexpr uint32_t POINTS = 0x04;    // CFramePoint *[9]
constexpr int NPOINTS = 9;
constexpr uint32_t DEPS_FIRST = 0x34; // dependents list: first entry (0 or tagged when empty)
constexpr uint32_t RETRY = 0x38;     // byte
constexpr uint8_t RETRY_INIT = 6;
// dependents entry
constexpr uint32_t DEP_NEXT = 0x04, DEP_FRAME = 0x08;
// CFramePoint vtable slot 3: GetRelativeTo (__thiscall, no arguments)
constexpr uint32_t PT_GETREL = 0x0C;

constexpr int MAX_CAND = 32;

struct Globals {
    const uint32_t *linkOffset; // client: (uint32_t *)0xCF0BEC
    uint32_t sentinel;          // client: 0xCF0BF0
};

inline uint32_t &m32(uint32_t a) { return *(uint32_t *)(uintptr_t)a; }
inline uint8_t &m8(uint32_t a) { return *(uint8_t *)(uintptr_t)a; }
inline bool isEnd(uint32_t v) { return (v & 1) || v == 0; }

typedef uint32_t(__fastcall *GetRelFn)(uint32_t point, int edx);
inline uint32_t relativeTo(uint32_t point) { return ((GetRelFn)(uintptr_t)m32(m32(point) + PT_GETREL))(point, 0); }

inline uint32_t linkOf(const Globals &g, uint32_t frame) { return frame ? frame + *g.linkOffset : g.sentinel; }
inline bool pending(const Globals &g, uint32_t frame) { return m32(linkOf(g, frame) + 4) != 0; }

// The client's per-frame test in 0x7681B0: all 9 points are asked (no early
// exit), any match counts.
inline bool anchoredTo(uint32_t frame, uint32_t target) {
    bool hit = false;
    for (int i = 0; i < NPOINTS; i++) {
        uint32_t p = m32(frame + POINTS + 4 * i);
        if (p && relativeTo(p) == target) hit = true;
    }
    return hit;
}

// TSLink::NextLink(-1) (0x768FC0).
inline uint32_t nextLink(uint32_t link) {
    uint32_t v = m32(link + 4);
    if (isEnd(v)) return v & ~1u;
    return v + (link - m32(m32(link) + 4));
}

// TSLink::Unlink as inlined in 0x7681B0.
inline void unlink(uint32_t link) {
    uint32_t n = nextLink(link);
    m32(n) = m32(link);
    m32(m32(link) + 4) = m32(link + 4);
    m32(link) = 0;
    m32(link + 4) = 0;
}

// 0x7681B0's search: first pending frame anchored to `self`, or 0.
inline uint32_t findReference(const Globals &g, uint32_t self) {
    uint32_t e = m32(g.sentinel + 4);
    if (isEnd(e)) e = 0;
    while (!isEnd(e)) {
        if (anchoredTo(e, self)) return e;
        e = m32(e + *g.linkOffset + 4);
    }
    return 0;
}

// 0x7681B0's insertion: unlink if half-linked, insert before `found`'s link
// (or the sentinel = at the tail), retry counter = 6.
inline void insert(const Globals &g, uint32_t self, uint32_t found) {
    uint32_t l = linkOf(g, self);
    if (m32(l)) unlink(l);
    uint32_t t = linkOf(g, found);
    uint32_t p = m32(t);
    m32(l) = p;
    m32(l + 4) = m32(p + 4);
    m32(p + 4) = self;
    m32(t) = l;
    m8(self + RETRY) = RETRY_INIT;
}

// Literal port of 0x7681B0 (reference for the test).
inline void queueReference(const Globals &g, uint32_t self) {
    if (pending(g, self)) return;
    insert(g, self, findReference(g, self));
}

enum Path { PATH_NONE, PATH_ONE, PATH_WALK, PATH_FALLBACK };

// Fast search. Returns PATH_FALLBACK (and leaves *found alone) when it can't
// decide: more than MAX_CAND pending dependents, or a pending dependent that
// the walk from the head did not reach (list not as expected).
inline Path findFast(const Globals &g, uint32_t self, uint32_t *found) {
    uint32_t off = *g.linkOffset;
    uint32_t cand[MAX_CAND];
    int k = 0;
    uint32_t e = m32(self + DEPS_FIRST);
    if (isEnd(e)) e = 0;
    while (!isEnd(e)) {
        uint32_t f = m32(e + DEP_FRAME);
        if (f && m32(f + off + 4) != 0 && anchoredTo(f, self)) {
            if (k == MAX_CAND) return PATH_FALLBACK;
            cand[k++] = f;
        }
        e = m32(e + DEP_NEXT);
    }
    if (k == 0) {
        *found = 0;
        return PATH_NONE;
    }
    if (k == 1) {
        *found = cand[0];
        return PATH_ONE;
    }
    uint32_t x = m32(g.sentinel + 4);
    while (!isEnd(x)) {
        for (int i = 0; i < k; i++)
            if (cand[i] == x) {
                *found = x;
                return PATH_WALK;
            }
        x = m32(x + off + 4);
    }
    return PATH_FALLBACK;
}

struct Stats {
    uint32_t calls, already, none, one, walk, fallback, verified, mismatches;
};

// The detour body shared by both DLLs (self != 0). Returns false when the
// caller must run the client's function instead (PATH_FALLBACK). With
// `verify` the client's search also runs; on a difference
// onMismatch(self, client's answer, fast answer, mismatch count) is called
// and the client's answer is kept.
template <class OnMismatch>
inline bool queueFast(const Globals &g, uint32_t self, bool verify, Stats &s, OnMismatch onMismatch) {
    s.calls++;
    if (pending(g, self)) { // the client returns at once too
        s.already++;
        return true;
    }
    uint32_t found = 0;
    switch (findFast(g, self, &found)) {
    case PATH_NONE: s.none++; break;
    case PATH_ONE: s.one++; break;
    case PATH_WALK: s.walk++; break;
    case PATH_FALLBACK: s.fallback++; return false;
    }
    if (verify) {
        s.verified++;
        uint32_t ref = findReference(g, self);
        if (ref != found) {
            onMismatch(self, ref, found, ++s.mismatches);
            found = ref;
        }
    }
    insert(g, self, found);
    return true;
}

} // namespace uilayout
