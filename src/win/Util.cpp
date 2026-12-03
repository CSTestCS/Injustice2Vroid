#include "Util.h"

#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace i2v {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

const std::string& modDir() {
    static std::string dir = [] {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(sizeof buf / sizeof buf[0]));
        std::wstring exe(buf, n);
        size_t slash = exe.find_last_of(L"\\/");
        std::wstring d = (slash == std::wstring::npos ? L"." : exe.substr(0, slash)) + L"\\Injustice2Vroid\\";
        CreateDirectoryW(d.c_str(), nullptr);
        CreateDirectoryW((d + L"avatars").c_str(), nullptr);
        return narrow(d);
    }();
    return dir;
}

namespace {
int g_guardLevel = 0;
bool g_guardEntered = false;
std::wstring guardPath() { return widen(writableDir() + "crashguard.txt"); }
}  // namespace

int crashGuardEnter() {
    int level = 0;
    if (FILE* f = _wfopen(guardPath().c_str(), L"r")) {
        if (std::fscanf(f, "%d", &level) != 1) level = 1;
        std::fclose(f);
    }
    g_guardLevel = level;
    g_guardEntered = true;
    if (FILE* f = _wfopen(guardPath().c_str(), L"w")) {
        std::fprintf(f, "%d\n", level + 1);
        std::fclose(f);
    }
    return level;
}

int crashGuardLevel() { return g_guardLevel; }

void crashGuardLeave() {
    // Only the process that recorded the start may clear it (not e.g. a crash reporter).
    if (g_guardEntered) DeleteFileW(guardPath().c_str());
}

bool fileExists(const std::string& p) {
    DWORD a = GetFileAttributesW(widen(p).c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool readFileText(const std::string& p, std::string& out) {
    std::ifstream f(widen(p).c_str(), std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool writeFileText(const std::string& p, const std::string& text) {
    std::wstring tmp = widen(p + ".tmp");
    {
        std::ofstream f(tmp.c_str(), std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << text;
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), widen(p).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

long long fileTimestamp(const std::string& p) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(widen(p).c_str(), GetFileExInfoStandard, &d)) return 0;
    return (long long)(((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime);
}

bool dirWritable(const std::string& dir) {
    std::wstring probe = widen(dir + "write.test");
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

const std::string& writableDir() {
    // The mod folder, unless the game runs without permission to write there
    // (e.g. Steam library under Program Files): then %LOCALAPPDATA%\Injustice2Vroid.
    static std::string dir = [] {
        if (dirWritable(modDir())) return modDir();
        wchar_t buf[MAX_PATH] = {};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        if (!n || n >= MAX_PATH) return modDir();
        std::wstring d = std::wstring(buf) + L"\\Injustice2Vroid\\";
        CreateDirectoryW(d.c_str(), nullptr);
        return narrow(d);
    }();
    return dir;
}

std::string logPath() { return writableDir() + "Injustice2Vroid.log"; }

namespace {
std::mutex g_logMutex;
std::deque<std::string> g_recent;
FILE* g_logFile = nullptr;
}

void logf(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2200];
    snprintf(line, sizeof line, "[%02d:%02d:%02d.%03d] %s", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (!g_logFile) g_logFile = _wfopen(widen(logPath()).c_str(), L"w");
    if (g_logFile) {
        fprintf(g_logFile, "%s\n", line);
        fflush(g_logFile);
    }
    g_recent.push_back(line);
    while (g_recent.size() > 200) g_recent.pop_front();
}

std::deque<std::string> recentLog() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    return g_recent;
}

}  // namespace i2v
