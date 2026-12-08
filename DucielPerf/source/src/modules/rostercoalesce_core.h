// Roster event coalescing (0.9.22, setting rostercoalesce), the part that
// does not touch the client: which dispatches go through, which are dropped,
// and which are sent once more at the end of the frame. See
// docs/roster-coalesce.md.
//
// The client signals argument-less events through FrameScript_SignalEvent
// 0x703E50 (__fastcall, ecx = event id). In a big multibox pull the server
// sends ~80 group updates in one frame; each fires PARTY_MEMBERS_CHANGED,
// RAID_ROSTER_UPDATE, ... to every frame registered for them (PerfLog: 9480
// PARTY_MEMBERS_CHANGED dispatches, 479 ms of Lua in one 601 ms frame).
//
// Rule, per coalesced event:
//   - the first signal in a frame is dispatched at once (same timing as the
//     client: a single roster change is seen exactly as before);
//   - further signals of the same event in that frame are dropped and the
//     event is marked pending;
//   - at the end of the frame (SceneEnd, before the next frame's packets and
//     OnUpdate scripts) each pending event is dispatched once more, in the
//     order its first drop happened, so every handler sees the final state.
// These events carry no arguments (the no-argument dispatcher is the only one
// hooked), so nothing is lost but the repeat count.
//
// If no frame end arrives for STALE_MS (minimised client not rendering, a
// long loading screen), the next signal counts as the first of a new frame:
// nothing waits longer than that.
#pragma once

#include <stdint.h>

namespace rostercoalesce {

// Event ids of build 5875 (name table 0xBE1198, 4 bytes per id).
constexpr uint32_t EV_PARTY_MEMBERS_CHANGED = 0xDA;     // 218
constexpr uint32_t EV_PARTY_LEADER_CHANGED = 0xDB;      // 219
constexpr uint32_t EV_PARTY_LOOT_METHOD_CHANGED = 0xDE; // 222
constexpr uint32_t EV_RAID_ROSTER_UPDATE = 0x1F3;       // 499
constexpr int SLOTS = 4;
constexpr uint32_t k_ids[SLOTS] = {EV_PARTY_MEMBERS_CHANGED, EV_RAID_ROSTER_UPDATE, EV_PARTY_LEADER_CHANGED,
                                   EV_PARTY_LOOT_METHOD_CHANGED};
constexpr uint32_t STALE_MS = 1000;

inline int slotOf(uint32_t id) {
    switch (id) {
    case EV_PARTY_MEMBERS_CHANGED: return 0;
    case EV_RAID_ROSTER_UPDATE: return 1;
    case EV_PARTY_LEADER_CHANGED: return 2;
    case EV_PARTY_LOOT_METHOD_CHANGED: return 3;
    default: return -1;
    }
}

struct State {
    uint32_t frame = 1;            // current frame number (advanced by flush)
    uint32_t frame_tick = 0;       // tick count when the current frame started (0: not yet known)
    uint32_t seen[SLOTS] = {};     // frame in which the slot was last dispatched
    bool pending[SLOTS] = {};
    int order[SLOTS] = {};         // pending slots in first-drop order
    int npending = 0;
    bool flushing = false;
    // Totals since start (for /dperf status and the stats function).
    uint32_t dropped = 0;    // signals not dispatched
    uint32_t trailing = 0;   // end-of-frame dispatches
    uint32_t passed = 0;     // first-in-frame dispatches of coalesced events
};

// Returns true when the signal must be dispatched now, false when dropped.
// `now` is a millisecond tick (GetTickCount).
inline bool onSignal(State &s, uint32_t id, uint32_t now) {
    int k = slotOf(id);
    if (k < 0 || s.flushing) return true;
    if (s.frame_tick && now - s.frame_tick >= STALE_MS) {
        // No frame end for a while: start a new frame here. Pending events
        // stay pending (the dispatch below covers this one).
        s.frame++;
        s.frame_tick = now;
    }
    if (s.seen[k] != s.frame) {
        s.seen[k] = s.frame;
        if (s.pending[k]) { // stale-frame case: this dispatch supersedes the pending one
            s.pending[k] = false;
            int j = 0;
            for (int i = 0; i < s.npending; i++)
                if (s.order[i] != k) s.order[j++] = s.order[i];
            s.npending = j;
        }
        s.passed++;
        return true;
    }
    s.dropped++;
    if (!s.pending[k]) {
        s.pending[k] = true;
        s.order[s.npending++] = k;
    }
    return false;
}

// End of frame: dispatch each pending event once (dispatch(id)), then start a
// new frame. Signals raised by the handlers during the flush go through.
template <class Dispatch> int flush(State &s, uint32_t now, Dispatch dispatch) {
    int n = s.npending;
    if (n) {
        int ids[SLOTS];
        for (int i = 0; i < n; i++) ids[i] = s.order[i];
        for (int i = 0; i < n; i++) s.pending[ids[i]] = false;
        s.npending = 0;
        s.flushing = true;
        for (int i = 0; i < n; i++) dispatch(k_ids[ids[i]]);
        s.flushing = false;
        s.trailing += n;
    }
    s.frame++;
    s.frame_tick = now;
    return n;
}

} // namespace rostercoalesce
