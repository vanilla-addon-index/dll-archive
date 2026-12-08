// Nested addons (setting nestedaddons): see nestedaddons.cpp.
#pragma once

namespace nested {
bool install();          // at startup, after the file hooks
int wanted();            // the setting
bool setWanted(bool on); // applies at the next account login
void registerLua();      // DucielPerf_GetNestedAddons
} // namespace nested
