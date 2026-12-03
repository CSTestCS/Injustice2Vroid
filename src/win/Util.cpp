#include "Util.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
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

// ---------------------------------------------------------------- start-up trace
void bootTrace(const char* msg) {
    wchar_t path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (!n || n > MAX_PATH - 32) return;
    lstrcatW(path, L"Injustice2Vroid-boot.log");
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[600];
    int len = wsprintfA(line, "[%02d:%02d:%02d.%03d pid %lu tid %lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                        GetCurrentProcessId(), GetCurrentThreadId());
    int m = lstrlenA(msg);
    if (m > 500) m = 500;
    CopyMemory(line + len, msg, size_t(m));
    len += m;
    line[len++] = '\r';
    line[len++] = '\n';
    DWORD written = 0;
    WriteFile(h, line, DWORD(len), &written, nullptr);
    CloseHandle(h);
}

// ---------------------------------------------------------------- folders
// Plain globals filled by initPaths() (called first thing on the mod's thread),
// computed with Win32 calls only: no function-local statics on this path.
namespace {
std::string g_modDir, g_writableDir;
SRWLOCK g_pathLock = SRWLOCK_INIT;

bool dirWritableW(const std::wstring& dir) {
    std::wstring probe = dir + L"write.test";
    HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}
}  // namespace

void initPaths() {
    AcquireSRWLockExclusive(&g_pathLock);
    if (g_modDir.empty()) {
        wchar_t buf[MAX_PATH * 2] = {};
        DWORD n = GetModuleFileNameW(nullptr, buf, DWORD(sizeof buf / sizeof buf[0]));
        std::wstring exe(buf, n);
        size_t slash = exe.find_last_of(L"\\/");
        std::wstring d = (slash == std::wstring::npos ? std::wstring(L".") : exe.substr(0, slash)) + L"\\Injustice2Vroid\\";
        CreateDirectoryW(d.c_str(), nullptr);
        CreateDirectoryW((d + L"avatars").c_str(), nullptr);
        std::wstring w = d;
        if (!dirWritableW(d)) {
            // The game may not be allowed to write there (e.g. Steam library under Program Files).
            wchar_t la[MAX_PATH] = {};
            DWORD k = GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH);
            if (k && k < MAX_PATH) {
                w = std::wstring(la) + L"\\Injustice2Vroid\\";
                CreateDirectoryW(w.c_str(), nullptr);
            }
        }
        g_writableDir = narrow(w);
        g_modDir = narrow(d);
    }
    ReleaseSRWLockExclusive(&g_pathLock);
}

const std::string& modDir() {
    if (g_modDir.empty()) initPaths();
    return g_modDir;
}

const std::string& writableDir() {
    if (g_modDir.empty()) initPaths();
    return g_writableDir;
}

std::string logPath() { return writableDir() + "Injustice2Vroid.log"; }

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

namespace {
SRWLOCK g_logLock = SRWLOCK_INIT;
std::deque<std::string> g_recent;
HANDLE g_logFile = INVALID_HANDLE_VALUE;
bool g_logTried = false;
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
    snprintf(line, sizeof line, "[%02d:%02d:%02d.%03d] %s\r\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
    std::string path = g_logTried ? std::string() : logPath();
    AcquireSRWLockExclusive(&g_logLock);
    if (!g_logTried) {
        g_logTried = true;
        g_logFile = CreateFileW(widen(path).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_logFile == INVALID_HANDLE_VALUE) bootTrace(("cannot create log file " + path).c_str());
    }
    if (g_logFile != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(g_logFile, line, DWORD(strlen(line)), &written, nullptr);
    }
    size_t len = strlen(line);
    if (len >= 2) line[len - 2] = 0;
    g_recent.push_back(line);
    while (g_recent.size() > 200) g_recent.pop_front();
    ReleaseSRWLockExclusive(&g_logLock);
}

std::deque<std::string> recentLog() {
    AcquireSRWLockShared(&g_logLock);
    std::deque<std::string> r = g_recent;
    ReleaseSRWLockShared(&g_logLock);
    return r;
}

}  // namespace i2v
