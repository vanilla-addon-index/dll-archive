// World boss lockouts (setting worldboss, 1.0): see worldboss.cpp and worldboss_core.h.
#pragma once

namespace worldboss {
int on();             // the setting
bool setOn(bool on);  // live
void registerLua();   // DucielPerf_WorldBoss* (every Lua state)
} // namespace worldboss
