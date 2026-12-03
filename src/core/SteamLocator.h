// Parsing helpers for Steam's text files, used by the installer to find the
// game: libraryfolders.vdf (library locations) and appmanifest_<id>.acf.
#pragma once
#include <string>
#include <vector>

namespace i2v {

constexpr const char* kInjustice2AppId = "627270";

// Returns every Steam library root listed in libraryfolders.vdf (old and new formats).
std::vector<std::string> parseLibraryFolders(const std::string& vdfText);
// Returns the "installdir" value of an appmanifest .acf file ("" if missing).
std::string parseAcfInstallDir(const std::string& acfText);

}  // namespace i2v
