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

DWORD WINAPI initThread(LPVOID) {
    // Give the game a moment to load its own D3D runtime before probing it.
    Sleep(1500);
    i2v::logf("Injustice2Vroid starting (mod folder: %s)", i2v::modDir().c_str());
    int level = i2v::crashGuardEnter();
    if (level >= 2) {
        i2v::logf("SAFE MODE: the game did not exit cleanly twice in a row with the mod active. "
                  "The mod stays inactive this time. Delete %scrashguard.txt to retry.", i2v::modDir().c_str());
        return 0;
    }
    if (level == 1)
        i2v::logf("SAFE MODE: the last start did not exit cleanly - reading game memory is disabled for this run");
    for (int attempt = 0; attempt < 10 && !i2v::installHooks(); ++attempt) Sleep(1000);
    return 0;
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
        if (isGameProcess()) {
            HANDLE t = CreateThread(nullptr, 0, initThread, nullptr, 0, nullptr);
            if (t) CloseHandle(t);
        }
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
