// World packet record (netrec) and replay (netplay); see netrec.cpp.
#pragma once

namespace netrec {
bool install();      // DllMain: hooks only when netrec or netplay is set in ducielperf.cfg
void registerLua();  // DucielPerf_NetRec / NetPlay / NetPlayStatus
void onSceneEnd();   // main thread, every frame (before the client's SceneEnd)
bool installed();
bool replaying();     // a replay runs (live world messages dropped): world boss lockouts ignore it
} // namespace netrec
