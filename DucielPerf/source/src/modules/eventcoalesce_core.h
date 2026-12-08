// Unit and bag event coalescing (1.0, settings coalesce_aura, coalesce_health,
// coalesce_power, coalesce_bags; all default off), the part that does not touch the
// client: which signals of FrameScript_SignalEvent 0x703F50 go through, which are
// dropped, and which are sent once more at the end of the frame. Same rule as
// rostercoalesce (rostercoalesce_core.h), but keyed by event *and argument*.
// Why and how: docs/event-dispatch.md.
//
// The client signals events with arguments through 0x703F50 (cdecl:
// id, format, args...). The coalesced events carry exactly one argument:
//
//   UNIT_AURA, UNIT_HEALTH, UNIT_MANA, UNIT_RAGE, UNIT_ENERGY, UNIT_FOCUS
//       format "%s", arg1 = the unit token ("raid17", "target", "player"...).
//       A unit is signalled once per token that names it, so "target" and
//       "raid17" are separate keys even when they are the same player.
//   BAG_UPDATE
//       format "%d", arg1 = the bag id (-2 .. 10).
//
// Rule, per key (event id, arg1), within one rendered frame:
//   - the first signal is dispatched at once (same timing as the client);
//   - further signals with the same key in that frame are dropped and the key
//     is marked pending;
//   - at the end of the frame (SceneEnd, before the next frame's packets and
//     OnUpdate scripts) each pending key is dispatched once more, with the same
//     argument, in the order of its first drop.
// The argument is the whole content of these events, so a handler sees the same
// event it would have seen last; it reads the state (UnitHealth, UnitBuff,
// GetContainerItemInfo) at that moment, which is the state after the last one.
// What is lost: the count of repeats within one frame, and the intermediate
// values of that frame (never drawn: the screen shows the frame's end).
//
// Anything else passes untouched: other events, another format (a DLL signalling
// UNIT_AURA with more arguments, or with a number), an argument longer than
// ARGLEN - 1, a signal while the frame's key table is full (CAP keys), signals
// raised by the handlers of the end-of-frame dispatch.
//
// If no frame end arrives for STALE_MS (minimised client not rendering, a long
// loading screen), the next signal counts as the first of a new frame: nothing
// waits longer than that.
#pragma once

#include <stdint.h>
#include <string.h>

namespace eventcoalesce {

enum Class { NONE = -1, AURA = 0, HEALTH = 1, POWER = 2, BAGS = 3, NCLASS = 4 };

// Event names per class; ids are looked up by name in the client's event table at
// run time (the table SuperWoW extends).
struct Named {
    const char *name;
    Class cls;
};
constexpr Named k_events[] = {
    {"UNIT_AURA", AURA},     {"UNIT_HEALTH", HEALTH}, {"UNIT_MANA", POWER},  {"UNIT_RAGE", POWER},
    {"UNIT_ENERGY", POWER},  {"UNIT_FOCUS", POWER},   {"BAG_UPDATE", BAGS},
};
constexpr int NEVENTS = (int)(sizeof k_events / sizeof k_events[0]);
inline const char *className(int c) {
    static const char *const n[NCLASS] = {"aura", "health", "power", "bags"};
    return c >= 0 && c < NCLASS ? n[c] : "?";
}
// The format each class must be signalled with to be coalesced.
inline bool formatFits(int cls, const char *fmt) {
    if (!fmt) return false;
    if (cls == BAGS) return fmt[0] == '%' && fmt[1] == 'd' && fmt[2] == 0;
    return fmt[0] == '%' && fmt[1] == 's' && fmt[2] == 0;
}

constexpr int ARGLEN = 48;      // longest string argument kept + 1 (unit tokens, GUID strings)
constexpr int CAP = 256;        // keys per frame
constexpr int SLOTS = 512;      // hash slots (power of two, > CAP)
constexpr uint32_t STALE_MS = 1000;

struct Key {
    uint32_t id;
    const char *fmt; // the caller's format string (client data), passed back as it was
    bool isstr;
    int32_t num;
    char str[ARGLEN];
};

struct Slot {
    Key k;
    uint32_t hash;
    uint32_t frame;  // frame the key was last dispatched in
    bool used, pending;
};

struct ClassStats {
    uint32_t passed;   // first-in-frame dispatches
    uint32_t dropped;  // signals not dispatched
    uint32_t trailing; // end-of-frame dispatches
    uint32_t skipped;  // signals of a coalesced event passed untouched (format, length, table full)
};

struct State {
    uint32_t frame = 1;      // current frame number (advanced by flush)
    uint32_t frame_tick = 0; // tick count when the current frame started (0: not yet known)
    Slot t[SLOTS];
    int16_t used[CAP];       // slots in use, cleared by flush
    int nused = 0;
    int16_t order[CAP];      // pending slots in first-drop order
    int npending = 0;
    bool flushing = false;
    ClassStats st[NCLASS] = {};
    Key out[CAP];            // flush's copy (the handlers may signal again while it runs)
    State() { memset(t, 0, sizeof t); }
};

inline uint32_t hashKey(uint32_t id, bool isstr, int32_t num, const char *s) {
    uint32_t h = 2166136261u ^ (id * 16777619u);
    if (isstr)
        for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    else
        h = (h ^ (uint32_t)num) * 16777619u;
    return h ? h : 1;
}

inline bool sameKey(const Key &k, uint32_t id, bool isstr, int32_t num, const char *s) {
    if (k.id != id || k.isstr != isstr) return false;
    return isstr ? strcmp(k.str, s) == 0 : k.num == num;
}

// Returns true when the signal must be dispatched now, false when dropped.
// `cls` is the event's class (NONE: not coalesced). `str` is arg1 for "%s",
// `num` for "%d". `now` is a millisecond tick (GetTickCount).
inline bool onSignal(State &s, uint32_t id, int cls, const char *fmt, const char *str, int32_t num,
                     uint32_t now) {
    if (cls < 0 || cls >= NCLASS || s.flushing) return true;
    ClassStats &cs = s.st[cls];
    if (!formatFits(cls, fmt)) return cs.skipped++, true;
    const bool isstr = cls != BAGS;
    if (isstr) {
        if (!str) return cs.skipped++, true;
        size_t n = strnlen(str, ARGLEN);
        if (n >= (size_t)ARGLEN) return cs.skipped++, true;
    }
    if (s.frame_tick && now - s.frame_tick >= STALE_MS) {
        // No frame end for a while: start a new frame here. Pending keys stay
        // pending (a dispatch of one of them below supersedes it).
        s.frame++;
        s.frame_tick = now;
    }
    const uint32_t h = hashKey(id, isstr, num, str);
    int i = (int)(h & (SLOTS - 1));
    for (int probe = 0; probe < SLOTS; probe++, i = (i + 1) & (SLOTS - 1)) {
        Slot &sl = s.t[i];
        if (!sl.used) break;
        if (sl.hash != h || !sameKey(sl.k, id, isstr, num, str)) continue;
        if (sl.frame != s.frame) { // seen in an earlier frame (stale case): this one goes through
            sl.frame = s.frame;
            if (sl.pending) {
                sl.pending = false;
                int j = 0;
                for (int q = 0; q < s.npending; q++)
                    if (s.order[q] != i) s.order[j++] = s.order[q];
                s.npending = j;
            }
            cs.passed++;
            return true;
        }
        cs.dropped++;
        if (!sl.pending) {
            sl.pending = true;
            s.order[s.npending++] = (int16_t)i;
        }
        return false;
    }
    if (s.nused >= CAP) return cs.skipped++, true; // table full: never drop what could not be sent again
    Slot &sl = s.t[i];
    sl.used = true;
    sl.pending = false;
    sl.hash = h;
    sl.frame = s.frame;
    sl.k.id = id;
    sl.k.fmt = fmt;
    sl.k.isstr = isstr;
    sl.k.num = isstr ? 0 : num;
    if (isstr) strcpy(sl.k.str, str);
    else sl.k.str[0] = 0;
    s.used[s.nused++] = (int16_t)i;
    cs.passed++;
    return true;
}

// End of frame: dispatch each pending key once (dispatch(const Key &)), clear the
// table, start a new frame. Signals raised by the handlers during the flush go
// through. `clsOf(id)` gives the class for the trailing counts.
template <class Dispatch, class ClassOf> int flush(State &s, uint32_t now, Dispatch dispatch, ClassOf clsOf) {
    int n = s.npending;
    for (int q = 0; q < n; q++) s.out[q] = s.t[s.order[q]].k;
    s.npending = 0;
    for (int q = 0; q < s.nused; q++) s.t[s.used[q]].used = false;
    s.nused = 0;
    s.frame++;
    s.frame_tick = now;
    if (n) {
        s.flushing = true;
        for (int q = 0; q < n; q++) {
            int c = clsOf(s.out[q].id);
            if (c >= 0 && c < NCLASS) s.st[c].trailing++;
            dispatch(s.out[q]);
        }
        s.flushing = false;
    }
    return n;
}

} // namespace eventcoalesce
