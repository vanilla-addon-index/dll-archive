// Site timer (0.9.16): time a `call rel32` in the client without knowing the
// callee's signature.
//
// Each slot has a small asm thunk. A call site redirected to thunk N (see
// callsite_core.h) enters it with the client's own arguments on the stack and
// in ECX/EDX. The thunk asks enter() for the real target; when timing, enter()
// swaps the return address on the stack for an exit stub and keeps the
// original on a shadow stack with the start time. The callee runs with its
// arguments untouched, cleans up its own stack (any convention), and returns
// to the exit stub, which reports the time and returns to the client's
// original address with EAX, EDX and the x87 stack as the callee left them.
//
// Not timed (passes straight through, nothing on the stack changes): another
// thread than the one set with setThread, timing off, or the shadow stack
// full (64 nested timed calls). One timed call costs two
// QueryPerformanceCounter reads.
//
// The thunks stay valid for the life of the process: a site may be switched
// back while a timed call is running (its return still goes through the exit
// stub, which works whatever the state).
#pragma once

#include <stdint.h>

namespace sitetimer {

constexpr int SLOTS = 224;
constexpr int DEPTH = 64;

// Called on the timing thread when a timed call returns: slot, QPC ticks.
typedef void (*DoneFn)(int slot, int64_t ticks);

uintptr_t thunk(int slot);              // address to point the call site at
void setTarget(int slot, uintptr_t t);  // what the thunk calls (before redirecting the site)
void setName(int slot, const char *name); // Tracy zone name (Tracy builds only); the string must live forever
uintptr_t target(int slot);
void setThread(uint32_t tid);           // the only thread that is timed
void setTiming(bool on);
void setDone(DoneFn f);
int depth();                            // timed calls in progress (0 between frames)

} // namespace sitetimer
