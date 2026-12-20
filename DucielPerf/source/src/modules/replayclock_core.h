// The client's clock in a watch replay (netrec.cpp; moved here in 1.2 so the host tests run
// it: tests/test_netrec.cpp). Pure logic: the real clock and the recorded time are given.
//
// OsGetAsyncTimeMs is the one source of game time. While a replay plays it follows the recorded
// time (stands still on a pause, runs ahead in a seek); while a map loads, or once the replay is
// over, it runs at real speed from where it is. It is therefore ahead of the PC's clock by
// minutes after seeks, and stays so for the rest of the process.
//
// It never goes back, from one replay to the next either. The client's main loop (0x420C00) sets
// the next frame's time (context +0x3C) from the clock read at the frame's start, and sleeps in
// WaitForSingleObject(that time - now) without handling its window's messages. Up to 1.1 the
// second replay of a process put the clock back to the PC's in the middle of the click's frame:
// the game slept for as long as the clock had been ahead (two freezes on 18 Dec 2026, killed).
#pragma once

#include <stdint.h>

namespace replayclock {

struct Clock {
    static constexpr uint32_t BUSY_CALLS = 300000;

    bool on, following;
    int64_t d;              // clock = recorded ms + d while following
    uint32_t last, real_last; // the last time given, and the PC's clock then
    uint32_t calls;         // main-thread calls this frame
    uint32_t spins;         // frames where the clock was let go (a busy wait on it)

    // A replay starts. The first of the process takes over from the PC's clock; a later one
    // goes on from where the clock is.
    void start(uint32_t real) {
        following = false;
        if (on) {
            atRealSpeed(real);
            return;
        }
        last = real_last = real;
        on = true;
    }
    // From here on the clock follows the recorded time, without a jump.
    void follow(int64_t rec_ms) {
        if (!on) return;
        d = (int64_t)last - rec_ms;
        following = true;
    }
    void letGo() { following = false; }
    // How far ahead of the PC's clock (negative: behind, after pauses).
    int32_t aheadMs(uint32_t real) const { return on ? (int32_t)(last + (following ? 0 : real - real_last) - real) : 0; }

    // The time to give to the client's main thread. rec_ms(): the recorded time, asked only when needed.
    template <typename RecMs> uint32_t now(uint32_t real, RecMs rec_ms) {
        if (!following) return atRealSpeed(real);
        uint32_t v;
        if (++calls > BUSY_CALLS) {
            // Some code waits for the clock to move (a busy loop on the main thread):
            // let it, one ms per call.
            if (calls == BUSY_CALLS + 1) spins++;
            v = last + 1;
        } else {
            v = (uint32_t)(rec_ms() + d);
        }
        return give(v, real);
    }

private:
    uint32_t atRealSpeed(uint32_t real) { return give(last + (real - real_last), real); }
    uint32_t give(uint32_t v, uint32_t real) {
        if ((int32_t)(v - last) < 0) v = last; // never back
        last = v;
        real_last = real;
        return v;
    }
};

// The connection's ping (1.3.1). The client sends CMSG_PING when the clock is 30 s past the last
// one (0x537FF0, the network thread; the time of the last one at connection +0x1A64), and a
// replay lets it out: it keeps the real connection alive. Up to 1.3 that was the replay's clock:
// one ping per +30 s jump. A server closes the connection of a player who keeps pinging less
// than about 27 s apart (MaNGOS, MaxOverspeedPings), so a series of quick jumps ended in a
// disconnection (19 Dec 2026). The two functions that time the pings are given the PC's clock.
struct PingThreads {
    enum Where { TIMER, PONG, N }; // 0x537FF0 (and the send it ends with), 0x537D60 (the latency)
    volatile uint32_t tid[N];      // the thread inside, 0: none
    bool in(uint32_t thread) const { return thread != 0 && (tid[TIMER] == thread || tid[PONG] == thread); }
};

// The last ping's time as the timer must read it: one noted on a replay's clock running ahead
// (a connection made after a replay, 0x537BC8) would hold the pings back for as long.
inline uint32_t lastPing(uint32_t last, uint32_t real) { return (int32_t)(last - real) > 0 ? real : last; }

} // namespace replayclock
