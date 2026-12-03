// Windows helpers: logging, paths, string conversion.
#pragma once
#include <windows.h>

#include <deque>
#include <mutex>
#include <string>

namespace i2v {

std::wstring widen(const std::string& utf8);
std::string narrow(const std::wstring& w);

// Appends a line to %TEMP%\Injustice2Vroid-boot.log using kernel32 only (safe in DllMain).
void bootTrace(const char* msg);
// Computes the folders below; call once early (the getters call it if needed).
void initPaths();

// <game exe dir>\Injustice2Vroid\ (with trailing backslash), UTF-8.
const std::string& modDir();
// The mod folder if the game may write to it, else %LOCALAPPDATA%\Injustice2Vroid\.
const std::string& writableDir();
std::string logPath();
bool fileExists(const std::string& utf8Path);
bool readFileText(const std::string& utf8Path, std::string& out);
bool writeFileText(const std::string& utf8Path, const std::string& text);
long long fileTimestamp(const std::string& utf8Path);

void logf(const char* fmt, ...);

// Crash guard: counts consecutive starts that did not end cleanly.
// crashGuardEnter() returns the count before this start (0 = last run was fine)
// and records this start; crashGuardLeave() clears it on a clean exit.
int crashGuardEnter();
int crashGuardLevel();
void crashGuardLeave();
// Last lines of the log, for the in-game console.
std::deque<std::string> recentLog();

}  // namespace i2v
