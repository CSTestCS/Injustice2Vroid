// Keeps ole32 / shell32 / dwmapi out of the DLL's import table. The mod is loaded
// as dinput8.dll while the game process starts; the fewer DLLs Windows has to
// load at that moment, the less can interfere with the game's own start-up.
// Each function below fills the import slot (__imp_X) the compiler calls
// through, and loads the real DLL on first use.
#include <windows.h>

namespace {
FARPROC lazyProc(const wchar_t* dll, const char* name) {
    HMODULE h = LoadLibraryW(dll);
    return h ? GetProcAddress(h, name) : nullptr;
}
}  // namespace

#define I2V_LAZY(dll, ret, fail, name, params, args)                                              \
    extern "C" ret WINAPI i2v_lazy_##name params {                                                \
        using Fn = ret(WINAPI*) params;                                                           \
        static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(lazyProc(dll, #name)));      \
        return fn ? fn args : fail;                                                               \
    }                                                                                             \
    extern "C" {                                                                                  \
    void* __imp_##name = reinterpret_cast<void*>(&i2v_lazy_##name);                               \
    }

// ole32
I2V_LAZY(L"ole32.dll", HRESULT, E_FAIL, CoCreateInstance, (const void* a, void* b, DWORD c, const void* d, void** e), (a, b, c, d, e))
I2V_LAZY(L"ole32.dll", HRESULT, E_FAIL, CoInitializeEx, (void* a, DWORD b), (a, b))
extern "C" void WINAPI i2v_lazy_CoUninitialize() {
    using Fn = void(WINAPI*)();
    static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(lazyProc(L"ole32.dll", "CoUninitialize")));
    if (fn) fn();
}
extern "C" {
void* __imp_CoUninitialize = reinterpret_cast<void*>(&i2v_lazy_CoUninitialize);
}
extern "C" void WINAPI i2v_lazy_CoTaskMemFree(void* p) {
    using Fn = void(WINAPI*)(void*);
    static Fn fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(lazyProc(L"ole32.dll", "CoTaskMemFree")));
    if (fn) fn(p);
}
extern "C" {
void* __imp_CoTaskMemFree = reinterpret_cast<void*>(&i2v_lazy_CoTaskMemFree);
}

// shell32
I2V_LAZY(L"shell32.dll", HINSTANCE, nullptr, ShellExecuteA, (HWND a, const char* b, const char* c, const char* d, const char* e, INT f), (a, b, c, d, e, f))
I2V_LAZY(L"shell32.dll", HINSTANCE, nullptr, ShellExecuteW, (HWND a, const wchar_t* b, const wchar_t* c, const wchar_t* d, const wchar_t* e, INT f), (a, b, c, d, e, f))

// dwmapi
I2V_LAZY(L"dwmapi.dll", HRESULT, E_FAIL, DwmEnableBlurBehindWindow, (HWND a, const void* b), (a, b))
I2V_LAZY(L"dwmapi.dll", HRESULT, E_FAIL, DwmGetColorizationColor, (DWORD* a, BOOL* b), (a, b))
I2V_LAZY(L"dwmapi.dll", HRESULT, E_FAIL, DwmIsCompositionEnabled, (BOOL* a), (a))
