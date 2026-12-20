// Nested addons (setting nestedaddons): see nestedaddons.cpp.
#pragma once

#include <string>
#include <vector>

namespace nested {
bool install();          // at startup, after the file hooks
int wanted();            // the setting
bool setWanted(bool on); // applies at the next account login
void registerLua();      // DucielPerf_GetNestedAddons
// Already in the client's addon list (from the MPQs, or registered earlier)? Any case.
bool listed(const char *name);
// Interface\AddOns\<path>: its subfolders and files; false if it cannot be listed.
bool listFolder(const std::string &path, std::vector<std::string> &dirs, std::vector<std::string> &files);
} // namespace nested
