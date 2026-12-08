// Frame-level compaction in one pass: the core, shared by the DLL
// (perf_framelevel.cpp) and the test (tests/test_framelevel.cpp).
//
// When a "toplevel" frame is shown, the client raises it (0x7650F0): it first
// closes the gaps between the frame levels used in the frame's strata
// (0x764EB0), then moves the frame above all of them. The client's gap
// closing walks its list of ALL frames (every frame ever created, tens of
// thousands with a large addon set) once per empty level and once per level
// it moves, so one raise costs (levels x frames) and takes 100-1000 ms.
//
// compact() gives the same result with one walk of the frame list:
//   1. walk the list once, mark which levels below the strata's level count
//      are used (by any frame, shown or not) and keep the frames of the strata;
//   2. replay the client's algorithm on the level numbers alone (see
//      reference() in the test, a literal port of 0x764EB0) to get each
//      level's new number and the new level count;
//   3. move each frame whose level changes once, in frame-list order, with the
//      client's own level setter (non-recursive, as the client calls it).
// The client may move a frame several times (once per gap below it); the end
// level and the order of frames inside each level are the same.
//
// Api provides (Top / Frame are opaque pointers):
//   static uint32_t count(Top t, int s);              strata level count
//   static void setCount(Top t, int s, uint32_t n);
//   static bool listUsed(Top t, int s, uint32_t lvl); shown-frame list of that level not empty
//   static Frame first(Top t);                        frame list (nullptr at the end)
//   static Frame next(Top t, Frame f);
//   static int strata(Frame f);
//   static uint32_t level(Frame f);
//   static void setLevel(Frame f, uint32_t lvl);      the client's setter, recurse = 0
//   static void *grow(void *p, size_t bytes);         realloc-like, nullptr on failure
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace framelevel {

constexpr uint32_t MAX_LEVELS = 1u << 16; // above this, leave it to the client

template <class Api> struct Compactor {
    typedef typename Api::Top Top;
    typedef typename Api::Frame Frame;

    // Scratch memory, kept between calls.
    Frame *frames = nullptr;
    uint32_t frames_cap = 0;
    uint32_t *map = nullptr; // per level: position, then new level
    uint8_t *used = nullptr;
    uint32_t levels_cap = 0;

    // Statistics.
    uint64_t calls = 0, fallbacks = 0, moved = 0;
    uint32_t last_frames = 0; // length of the frame list at the last call

    bool reserveLevels(uint32_t n) {
        if (n <= levels_cap) return true;
        uint32_t cap = levels_cap ? levels_cap : 256;
        while (cap < n) cap *= 2;
        uint32_t *m = (uint32_t *)Api::grow(map, cap * sizeof(uint32_t));
        if (!m) return false;
        map = m;
        uint8_t *u = (uint8_t *)Api::grow(used, cap);
        if (!u) return false;
        used = u;
        levels_cap = cap;
        return true;
    }

    bool pushFrame(uint32_t i, Frame f) {
        if (i >= frames_cap) {
            uint32_t cap = frames_cap ? frames_cap * 2 : 4096;
            Frame *p = (Frame *)Api::grow(frames, cap * sizeof(Frame));
            if (!p) return false;
            frames = p;
            frames_cap = cap;
        }
        frames[i] = f;
        return true;
    }

    // Returns false when nothing was changed and the caller must run the
    // client's own function instead.
    bool compact(Top top, int s) {
        calls++;
        uint32_t n = Api::count(top, s);
        if (n == 0) return true; // the client only writes the count back
        if (n > MAX_LEVELS || !reserveLevels(n)) {
            fallbacks++;
            return false;
        }
        memset(used, 0, n);

        // 1. One walk of the frame list.
        uint32_t nf = 0, total = 0;
        for (Frame f = Api::first(top); f; f = Api::next(top, f)) {
            total++;
            if (Api::strata(f) != s) continue;
            uint32_t lvl = Api::level(f);
            if (lvl >= n) continue; // never looked at by the client either
            used[lvl] = 1;
            if (!pushFrame(nf++, f)) {
                fallbacks++;
                return false;
            }
        }
        last_frames = total;
        // A shown frame missing from the frame list would make the result
        // differ from the client's: let the client handle that case.
        for (uint32_t l = 0; l < n; l++)
            if (!used[l] && Api::listUsed(top, s, l)) {
                fallbacks++;
                return false;
            }

        // 2. The client's algorithm on level numbers: map[pos] = original
        // level now at position pos.
        for (uint32_t l = 0; l < n; l++) map[l] = l;
        uint32_t end = n, i = 0;
        int64_t gap = -1;
        while (i < end) {
            if (used[map[i]]) {
                if (gap < 0) {
                    i++;
                    continue;
                }
                // Move positions [i, end) down to gap; check position i again
                // (it now holds the next level), as the client does.
                uint32_t shift = i - (uint32_t)gap;
                memmove(map + gap, map + i, (end - i) * sizeof(uint32_t));
                end -= shift;
                gap = -1;
            } else {
                if (gap < 0) gap = i;
                i++;
            }
        }
        uint32_t new_count = gap >= 0 ? (uint32_t)gap : end;

        // map[] is now position -> original level for positions < end, and
        // every used level is at one of them. Invert it in place into
        // original level -> new level: map[p] >= p (levels only move down),
        // so writing map[orig] = p from the highest position down never
        // overwrites an entry still to be read. Only used levels are looked
        // up afterwards.
        for (uint32_t p = end; p-- > 0;) {
            uint32_t orig = map[p];
            map[orig] = p;
        }

        // 3. Move the frames.
        for (uint32_t k = 0; k < nf; k++) {
            Frame f = frames[k];
            uint32_t lvl = Api::level(f);
            uint32_t to = map[lvl];
            if (to != lvl) {
                Api::setLevel(f, to);
                moved++;
            }
        }
        Api::setCount(top, s, new_count);
        return true;
    }
};

} // namespace framelevel
