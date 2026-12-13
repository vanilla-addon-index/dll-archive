// Network message journal (netlog, 1.0.1); see netlog.cpp.
#pragma once

#include <stdint.h>

#include "crashsafe_text.h"

namespace netlog {
// DllMain, after netrec::install: setting netlog. `hooks`: netrec's detours of
// NetClient::ProcessMessage / Send are in (they feed the journal).
void install(bool hooks);
extern volatile bool g_on; // checked by the detours before calling in

// From netrec's detours. `msg` / `store` are the CDataStore of the message.
// nested: handled inside another message's handler; dropped / blocked: a replay runs.
void onReceive(uint32_t msg, bool nested, bool dropped);
uint32_t sendOp(uint32_t store); // the opcode of a message the client sends (0: unreadable)
void onSend(uint32_t store, bool blocked);

void onWorldLeft();  // World_HandleLogoutCleanup (logout, kick, disconnect): journal to ducielperf_net.log
void registerLua();  // DucielPerf_NetLog (/dperf netlog)

int on();
bool setOn(int v);
int installed();

// Crash report: what the logout messages say and the last `n` messages. Crash-safe:
// no allocation, no lock, no C library.
void formatForCrash(crashsafe::Text &t, uint32_t n);
} // namespace netlog
