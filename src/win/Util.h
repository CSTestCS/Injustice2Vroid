// Windows helpers: logging, paths, string conversion.
#pragma once
#include <windows.h>

#include <deque>
#include <mutex>
#include <string>

namespace i2v {

std::wstring widen(const std::string& utf8);
std::string narrow(const std::wstring& w);

// <game exe dir>\Injustice2Vroid\ (with trailing backslash), UTF-8.
const std::string& modDir();
bool fileExists(const std::string& utf8Path);
bool readFileText(const std::string& utf8Path, std::string& out);
bool writeFileText(const std::string& utf8Path, const std::string& text);
long long fileTimestamp(const std::string& utf8Path);

void logf(const char* fmt, ...);
// Last lines of the log, for the in-game console.
std::deque<std::string> recentLog();

}  // namespace i2v
