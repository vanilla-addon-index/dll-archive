// World packet record (netrec) and replay (netplay); see netrec.cpp.
#pragma once

namespace netrec {
bool install();      // DllMain: hooks only when netrec or netplay is set in ducielperf.cfg
void registerLua();  // DucielPerf_NetRec / NetPlay / NetPlayStatus
void onSceneEnd();   // main thread, every frame (before the client's SceneEnd)
void onWorldLeft();  // the client's logout cleanup starts (logout, connection lost)
bool installed();
bool replaying();     // a replay runs (live world messages dropped): world boss lockouts ignore it
} // namespace netrec
