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
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE inst, DWORD version, REFIID riid, LPVOID* out, LPUNKNOWN outer) {
    using Fn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    if (!g_realDinput) {
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        g_realDinput = LoadLibraryW((std::wstring(sys) + L"\\dinput8.dll").c_str());
    }
    Fn real = g_realDinput ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(g_realDinput, "DirectInput8Create"))) : nullptr;
    return real ? real(inst, version, riid, out, outer) : E_FAIL;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        if (isGameProcess()) {
            HANDLE t = CreateThread(nullptr, 0, initThread, nullptr, 0, nullptr);
            if (t) CloseHandle(t);
        }
    } else if (reason == DLL_PROCESS_DETACH && reserved == nullptr) {
        // Explicit unload only (not process exit): restore the game's state.
        i2v::Mod::get().shutdown();
        i2v::removeHooks();
    }
    return TRUE;
}
