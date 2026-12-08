// GPU time per frame (0.9.38): see gputimer.cpp. Main thread, around GxScenePresent.
#pragma once

#include <stdint.h>

namespace gputimer {
void beforePresent();                    // the frame's last commands are submitted
int afterPresent(double *ms_out, int max); // results back (oldest first), then starts the next frame
int support();                           // -1 not tried yet, 0 not available, 1 working
double lastMs();
uint64_t measured();
uint64_t disjointFrames(); // results discarded (clock change)
uint64_t skippedFrames();  // frames not measured (all slots still waiting)
} // namespace gputimer

namespace gputimer {
struct SystemStats {
    int wowClients; // processes with a WoW game window, this one included
    int foreground; // 1: this client's window is the foreground window
    int minimized;  // 1: this client's window is minimized
    uint32_t samples;
};
void sampleSystem(); // main thread: samples at most once a second
// Main thread. 1.0: samples on demand (at most once a second) instead of every second from
// the frame end: the EnumWindows walk ran on the main thread whether anything read it or not.
const SystemStats &systemStats();
} // namespace gputimer
