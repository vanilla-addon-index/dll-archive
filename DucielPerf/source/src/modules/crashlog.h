// Crash report (crashlog, 1.0.1); see crashlog.cpp.
#pragma once

#include <stdint.h>
#include <windows.h>

#include "crashsafe_text.h"

namespace crashlog {
typedef void (*NetFn)(crashsafe::Text &t, uint32_t n);

// DllMain: setting crashlog; queues the detour of the game's crash filter (0x64DF80).
// main_tid: the game's main thread id once known (0 before); net: the network journal.
bool install(const volatile DWORD *main_tid, NetFn net);
// The same on any filter function (tests/crash_harness.cpp); check: compare the game's
// prologue bytes first.
bool installAt(uintptr_t target, bool check, const volatile DWORD *main_tid, NetFn net, uintptr_t lua_state_ptr);

int on();
bool setOn(int v);
int installed();
} // namespace crashlog
