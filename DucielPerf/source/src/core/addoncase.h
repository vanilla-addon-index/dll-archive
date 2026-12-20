// Addon folder names (setting addoncase): see addoncase.cpp.
#pragma once

namespace addoncase {
bool install();          // at startup
void scanBegin();        // the client empties its addon list (each account login)
int wanted();            // the setting
bool setWanted(bool on); // applies at the next account login
void registerLua();      // DucielPerf_GetAddonCase
} // namespace addoncase
