// The camera's clock in a watch replay (netrec.cpp, cameraDetour). Pure logic on a camera
// object's bytes: tests/test_camclock.cpp runs it around the client's own zoom code.
//
// The client's camera (CGCamera) moves by elapsed time. A wheel notch (CameraZoomIn 0x50FC60,
// CameraZoomOut 0x50FCD0 -> 0x50FD40) only notes its start, the input event's time (0xCF0BC8,
// from OsGetAsyncTimeMs), and its end; the camera update (0x511BC0, which reads the clock again)
// then moves the distance by (now - start) * cameraDistanceMoveSpeed (0x5112D0).
// During a replay OsGetAsyncTimeMs follows the recording, and it keeps that offset after it
// (never back). Up to 1.1 the camera update alone got the PC's time, to keep moving while
// paused: start and now were on two clocks. After pauses (client clock behind), one notch moved
// the camera by the length of the pauses: to first person or to the maximum distance; after
// seeks or x2 (ahead), a notch did nothing until the PC's clock had caught up.
//
// Now the camera's clock goes on from the client's at the end of the last update, at the PC's
// speed, and the times the update leaves in the camera are moved to the client's clock: outside
// the update the camera only ever holds client times. When both clocks run at the same speed
// (x1, and all live play after a replay) the camera's clock is the client's and nothing is moved.
#pragma once

#include <stdint.h>
#include <string.h>

#include "netrec_core.h" // camstate: the easing blocks

namespace camclock {

namespace camstate = netrec::camstate;

constexpr uint32_t MODEL = 0x48, MODEL_TIME = 0x4C; // cinematic camera: its model, last animated
constexpr uint32_t MOVE_FLAGS = 0x128;              // two bits per movement: running, stop asked
constexpr uint32_t MOVE_START = 0x12C, MOVE_STOP = 0x144, MOVE_END = 0x15C; // u32 ms [N_MOVES]; end 0 = none
constexpr int N_MOVES = 6;                          // in, out, left, right, up, down
constexpr uint32_t TURN_TIME = 0x238;               // the mouse turn's start or end

// f(a time field's offset, the offset of the start it belongs to or 0) for each time in use.
template <class F> void eachTime(const uint8_t *cam, F f) {
    uint32_t moves = camstate::rdu(cam, MOVE_FLAGS), eases = camstate::rdu(cam, camstate::FLAGS);
    for (uint32_t i = 0; i < (uint32_t)N_MOVES; i++) {
        if (!(moves >> (2 * i) & 3)) continue;
        if (camstate::rdu(cam, MOVE_END + 4 * i)) f(MOVE_END + 4 * i, MOVE_START + 4 * i); // before its start
        if (moves >> (2 * i) & 2) f(MOVE_STOP + 4 * i, 0);
        f(MOVE_START + 4 * i, 0);
    }
    for (const camstate::Ease &e : camstate::EASES)
        if (eases & e.flag) f(e.block, 0);
    if (camstate::rdu(cam, TURN_TIME)) f(TURN_TIME, 0);
    if (camstate::rdu(cam, MODEL)) f(MODEL_TIME, 0);
}

struct Clock {
    bool set;
    uint32_t client0, real0; // the client's clock and the PC's at the end of the last update

    uint32_t now(uint32_t real) const { return client0 + (real - real0); }

    // Before the update. Between two updates the client's clock can run ahead (x2, a seek): what
    // started meanwhile starts now, not in the camera's future.
    void begin(uint8_t *cam, uint32_t client, uint32_t real) {
        if (!set) client0 = client, real0 = real, set = true;
        uint32_t t = now(real);
        int32_t ahead = (int32_t)(client - t);
        if (!cam || ahead <= 0) return;
        auto late = [&](uint32_t v) { // ms to take off a time between the two clocks
            int32_t d = (int32_t)(v - t);
            return d > 0 && d <= ahead ? (uint32_t)d : 0u;
        };
        eachTime(cam, [&](uint32_t off, uint32_t start) {
            uint32_t v = camstate::rdu(cam, off);
            camstate::wru(cam, off, v - late(start ? camstate::rdu(cam, start) : v));
        });
    }

    // After the update: the camera's times back on the client's clock.
    void end(uint8_t *cam, uint32_t client, uint32_t real) {
        uint32_t shift = client - now(real);
        client0 = client, real0 = real;
        if (!cam || !shift) return;
        eachTime(cam, [&](uint32_t off, uint32_t) { camstate::wru(cam, off, camstate::rdu(cam, off) + shift); });
    }
};

} // namespace camclock
