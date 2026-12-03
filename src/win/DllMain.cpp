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

void boot(const char* msg) { i2v::bootTrace(msg); }

HMODULE g_self = nullptr;
HANDLE g_initThread = nullptr;
volatile LONG g_hooksStarted = 0;
DWORD g_initTid = 0;
volatile LONG g_exceptionsLogged = 0;

// Logs exceptions raised on the mod's start-up thread or inside the mod's code,
// so a thread that dies silently leaves a trace. Never handles them.
LONG CALLBACK exceptionTrace(EXCEPTION_POINTERS* ep) {
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    uintptr_t addr = uintptr_t(r->ExceptionAddress);
    uintptr_t base = uintptr_t(g_self);
    IMAGE_NT_HEADERS* nt = base ? reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew) : nullptr;
    bool inMod = nt && addr >= base && addr < base + nt->OptionalHeader.SizeOfImage;
    bool onInit = GetCurrentThreadId() == g_initTid;
    // Ignore C++ exceptions and debugger notifications from the game's own code.
    if ((inMod || onInit) && r->ExceptionCode != 0x406D1388 && r->ExceptionCode != DBG_PRINTEXCEPTION_C &&
        InterlockedIncrement(&g_exceptionsLogged) <= 20) {
        char msg[200];
        wsprintfA(msg, "EXCEPTION 0x%08lX at %s+0x%lX (thread %s), info %p %p", r->ExceptionCode, inMod ? "mod" : "other",
                  DWORD(inMod ? addr - base : addr), onInit ? "init" : "game", reinterpret_cast<void*>(r->NumberParameters > 0 ? r->ExceptionInformation[0] : 0),
                  reinterpret_cast<void*>(r->NumberParameters > 1 ? r->ExceptionInformation[1] : 0));
        boot(msg);
    }
    return EXCEPTION_CONTINUE_SEARCH;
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
    g_initTid = GetCurrentThreadId();
    boot("init thread started");
    i2v::initPaths();
    boot(("mod folder: " + i2v::modDir()).c_str());
    boot(("log: " + i2v::logPath()).c_str());
    i2v::logf("Injustice2Vroid loaded (mod folder: %s)", i2v::modDir().c_str());
    boot("log opened");
    int level = i2v::crashGuardEnter();
    boot(level ? "crash guard: previous start did not exit cleanly" : "crash guard: ok");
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
    boot("game window wait finished, scanning game code");
    if (level == 0) i2v::Mod::get().prescan();  // pattern scanning here, not on the render thread
    boot("game code scan finished");
    boot("installing Direct3D hooks");
    if (InterlockedExchange(&g_hooksStarted, 1) == 0)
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
    if (!once) {
        once = true;
        boot("game called DirectInput8Create");
        if (g_initThread) {
            DWORD code = 0;
            bool gone = WaitForSingleObject(g_initThread, 0) == WAIT_OBJECT_0;
            GetExitCodeThread(g_initThread, &code);
            char msg[160];
            wsprintfA(msg, "init thread %s (exit code 0x%08lX)", gone ? "has ENDED" : "is still running", code);
            boot(msg);
            if (gone && code != 0) {
                // The start-up thread was terminated or crashed: start the mod from the game's own thread.
                boot("fallback: starting the mod from the game thread");
                i2v::initPaths();
                i2v::logf("Injustice2Vroid loaded (fallback start; mod folder: %s)", i2v::modDir().c_str());
                if (i2v::crashGuardEnter() < 2 && InterlockedExchange(&g_hooksStarted, 1) == 0) {
                    bool ok = i2v::installHooks();
                    boot(ok ? "fallback: Direct3D hooks installed" : "fallback: Direct3D hooks FAILED");
                }
            }
        }
    }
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
        g_self = inst;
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
            AddVectoredExceptionHandler(0, exceptionTrace);
            g_initThread = CreateThread(nullptr, 0, initThread, nullptr, 0, nullptr);
            boot(g_initThread ? "DllMain: init thread created" : "DllMain: CreateThread FAILED");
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
