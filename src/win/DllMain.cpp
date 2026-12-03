// Entry point. The DLL is loaded by the game either as dinput8.dll (proxy,
// installed by the one-click installer) or as an .asi plugin via an ASI loader.
#include <windows.h>

#include "Mod.h"
#include "Util.h"

namespace i2v {
bool installHooks();
void removeHooks();
}

namespace {

HMODULE g_realDinput = nullptr;

// Minimal start-up trace in %TEMP%\Injustice2Vroid-boot.log, written with plain
// kernel32 calls only, so it works inside DllMain and before anything else runs.
void boot(const char* msg) {
    wchar_t dir[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, dir);
    if (!n || n > MAX_PATH - 32) return;
    lstrcatW(dir, L"Injustice2Vroid-boot.log");
    HANDLE h = CreateFileW(dir, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[512];
    int len = wsprintfA(line, "[%02d:%02d:%02d.%03d pid %lu tid %lu] %s\r\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                        GetCurrentProcessId(), GetCurrentThreadId(), msg);
    DWORD written = 0;
    WriteFile(h, line, DWORD(len), &written, nullptr);
    CloseHandle(h);
}

// The game's main window (Unreal Engine 3 class name). Hooking only after it
// exists keeps the mod out of the game's start-up (splash screen, loading).
bool gameWindowReady() {
    struct Ctx { DWORD pid; bool found; } ctx{GetCurrentProcessId(), false};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != c->pid || !IsWindowVisible(h)) return TRUE;
            wchar_t cls[128] = {};
            GetClassNameW(h, cls, 127);
            if (wcsstr(cls, L"LaunchUnrealUWindowsClient")) {
                c->found = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

DWORD WINAPI initThread(LPVOID) {
    boot("init thread started");
    boot("opening log");
    i2v::logf("Injustice2Vroid loaded (mod folder: %s, log: %s)", i2v::modDir().c_str(), i2v::logPath().c_str());
    int level = i2v::crashGuardEnter();
    if (level >= 2) {
        i2v::logf("SAFE MODE: the game did not exit cleanly twice in a row with the mod active. "
                  "The mod stays inactive this time. Delete crashguard.txt next to this log to retry.");
        return 0;
    }
    if (level == 1)
        i2v::logf("SAFE MODE: the last start did not exit cleanly - reading game memory is disabled for this run");
    i2v::logf("waiting for the game window...");
    DWORD start = GetTickCount();
    while (!gameWindowReady() && GetTickCount() - start < 180000) Sleep(500);
    i2v::logf(gameWindowReady() ? "game window found after %lu ms" : "game window not found after %lu ms - continuing anyway",
              GetTickCount() - start);
    Sleep(3000);
    if (level == 0) i2v::Mod::get().prescan();  // pattern scanning here, not on the render thread
    boot("installing Direct3D hooks");
    for (int attempt = 0; attempt < 10 && !i2v::installHooks(); ++attempt) Sleep(1000);
    boot("init thread done");
    return 0;
}

// "Injustice2Vroid.disable" next to the game exe turns the mod off (pure dinput8 pass-through).
bool disableFileNextToExe() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash || (slash - path) + 26 >= MAX_PATH) return false;
    lstrcpyW(slash + 1, L"Injustice2Vroid.disable");
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

bool isGameProcess() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path);
    for (auto& c : p) c = wchar_t(towlower(c));
    // Only activate inside the game, not in e.g. the crash reporter that may share the folder.
    return p.find(L"injustice2") != std::wstring::npos || GetFileAttributesW(L"Injustice2Vroid.force") != INVALID_FILE_ATTRIBUTES;
}

}  // namespace

// ------------------------------------------------------------------ dinput8 proxy
// Every export of the real dinput8.dll is forwarded to the system copy. A missing
// export makes Windows refuse to start any program that imports it.
static FARPROC realProc(const char* name) {
    if (!g_realDinput) {
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        g_realDinput = LoadLibraryW((std::wstring(sys) + L"\\dinput8.dll").c_str());
    }
    return g_realDinput ? GetProcAddress(g_realDinput, name) : nullptr;
}

template <class Fn>
static Fn real(const char* name) {
    return reinterpret_cast<Fn>(reinterpret_cast<void*>(realProc(name)));
}

extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD version, REFIID riid, LPVOID* out, LPUNKNOWN outer) {
    static bool once = false;
    if (!once) { once = true; boot("game called DirectInput8Create"); }
    auto fn = real<HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN)>("DirectInput8Create");
    return fn ? fn(inst, version, riid, out, outer) : E_FAIL;
}
extern "C" HRESULT WINAPI DllCanUnloadNow() {
    auto fn = real<HRESULT(WINAPI*)()>("DllCanUnloadNow");
    return fn ? fn() : S_FALSE;
}
extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID riid, LPVOID* out) {
    auto fn = real<HRESULT(WINAPI*)(REFCLSID, REFIID, LPVOID*)>("DllGetClassObject");
    return fn ? fn(clsid, riid, out) : CLASS_E_CLASSNOTAVAILABLE;
}
extern "C" HRESULT WINAPI DllRegisterServer() {
    auto fn = real<HRESULT(WINAPI*)()>("DllRegisterServer");
    return fn ? fn() : E_FAIL;
}
extern "C" HRESULT WINAPI DllUnregisterServer() {
    auto fn = real<HRESULT(WINAPI*)()>("DllUnregisterServer");
    return fn ? fn() : E_FAIL;
}
extern "C" const void* WINAPI GetdfDIJoystick() {
    auto fn = real<const void*(WINAPI*)()>("GetdfDIJoystick");
    return fn ? fn() : nullptr;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        boot(reserved ? "DllMain: loaded at process start" : "DllMain: loaded later (LoadLibrary)");
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        char exeA[MAX_PATH * 2] = {};
        WideCharToMultiByte(CP_UTF8, 0, exe, -1, exeA, sizeof exeA - 1, nullptr, nullptr);
        boot(exeA);
        if (!isGameProcess()) {
            boot("not the game process: forwarding DirectInput only");
        } else if (GetFileAttributesW(L"Injustice2Vroid.disable") != INVALID_FILE_ATTRIBUTES || disableFileNextToExe()) {
            boot("Injustice2Vroid.disable found: forwarding DirectInput only, mod inactive");
        } else {
            HANDLE t = CreateThread(nullptr, 0, initThread, nullptr, 0, nullptr);
            boot(t ? "DllMain: init thread created" : "DllMain: CreateThread FAILED");
            if (t) CloseHandle(t);
        }
        boot("DllMain: done");
    } else if (reason == DLL_PROCESS_DETACH && reserved != nullptr) {
        i2v::crashGuardLeave();  // normal process exit: not a crash
    } else if (reason == DLL_PROCESS_DETACH && reserved == nullptr) {
        i2v::crashGuardLeave();
        // Explicit unload only (not process exit): restore the game's state.
        i2v::Mod::get().shutdown();
        i2v::removeHooks();
    }
    return TRUE;
}
